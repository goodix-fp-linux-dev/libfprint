/*
 * Goodix 27c6:5110 / 27c6:5117 (511 family) driver.
 *
 * Port of the community goodixtls511 driver onto the shared
 * goodix-tls-* cores (proto, psk, session, image). The open sequence,
 * TLS pump and USB exchange follow goodix55x4.c; the scan pipeline
 * (fdt_mode, fdt_up/nav_0 calibration frame, fdt_down, one 0x20
 * capture, abs-diff against the calibration frame, min/max squash,
 * 64x80 crop) follows the survey goodix5xx.c/goodix511.c.
 *
 * UNVALIDATED ON HARDWARE: see goodix511.h. Opt-in only.
 *
 * Copyright (C) 2021 Alexander Meiler, Matthieu CHARETTE, Alireza S.N.
 * Copyright (C) 2026 Elvin Starry (port)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <config.h>
#define FP_COMPONENT "goodix511"

#include "drivers_api.h"
#include "goodix511.h"
#include "goodix511-profile.h"
#include "goodix-tls-bestofn.h"
#include "goodix-tls-image.h"
#include "goodix-tls-proto.h"
#include "goodix-tls-psk.h"
#include "goodix-tls-session.h"
#ifdef GOODIX511_USE_TOUCH
#include "goodix-touch/goodix-touch-driver.h"
#endif /* GOODIX511_USE_TOUCH */

#include "fpi-assembling.h"
#include "fpi-byte-utils.h"
#include "fpi-device.h"
#include "fpi-log.h"
#include "fp-image-device-private.h"

#include <string.h>

#define GOODIX511_MAX_TRANSFER 32768
#define GOODIX511_USB_TIMEOUT 3000
#define GOODIX511_PPMM (500.0 / 25.4)

#define GOODIX511_PSK_FILE_ENV "GOODIX511_PSK_FILE"
#define GOODIX511_PSK_FILE_DEFAULT "/var/lib/fprint/goodix511-psk/psk.hex"

/* Vendor-default TLS PSK (all-zero), matching the survey's
 * goodix_511_tls_psk fallback. */
static const guint8 zero_psk[GOODIX511_PSK_LEN] = { 0 };

typedef struct
{
  GByteArray *packet;
  gsize       write_offset;
  guint       reply_count;
  guint       replies_received;
} Goodix511Exchange;

#define GOODIX511_CAL_CACHE_PATH "/var/lib/fprint/goodix511-calibration.bin"

struct _FpiDeviceGoodix511
{
  FpImageDevice parent;

  gboolean claimed;
  guint8   interface_number;
  guint8   bulk_in;
  guint8   bulk_out;
  gboolean deactivating;
  FpiImageDeviceState state;
  FpiSsm  *scan_ssm;
  GCancellable *io_cancellable;

  GByteArray *rx_buffer;
  GPtrArray  *last_replies;
  GByteArray *config;

  GoodixTlsSession *tls_session;
  guint8 tls_psk[GOODIX511_PSK_LEN];

  /* Empty-frame calibration captured in fdt_up mode. */
  guint16 calibration_img[GOODIX511_FRAME_SIZE];
  gboolean calibration_valid;

  /* OTP bytes from the 0xa6 read; written back via 0x80 after open. */
  guint8 *otp;
  guint otp_len;

  guint16 last_frame[GOODIX511_FRAME_SIZE];

  /* Best-of-N burst state (GOODIX511_BEST_OF_N only). */
  GoodixTlsBestOfN bestofn;
  guint8 *prev_processed; /* 8-bit data of the previous processed frame */
  gsize prev_processed_len;
  FpImage *burst_ref_img; /* 8-bit calibration reference, first-frame score */
};

G_DECLARE_FINAL_TYPE (FpiDeviceGoodix511, fpi_device_goodix511, FPI,
                      DEVICE_GOODIX511, FpImageDevice)
G_DEFINE_TYPE (FpiDeviceGoodix511, fpi_device_goodix511,
               FP_TYPE_IMAGE_DEVICE)


static const guint8 zero_payload[] = { 0x00, 0x00 };
static const guint8 firmware_payload[] = { 0x00, 0x00 };
static const guint8 capture_payload[] = { 0x01, 0x00 };
static const guint8 nav0_payload[] = { 0x01, 0x00 };
static const guint8 query_mcu_payload[] = { 0x55, 0x00 };
static const guint8 nop_payload[] = { 0x00, 0x00, 0x00, 0x00 };

static void goodix511_reset_burst (FpiDeviceGoodix511 *self);

static void exchange_free (Goodix511Exchange *exchange)
{
  g_clear_pointer (&exchange->packet, g_byte_array_unref);
  g_free (exchange);
}

static GCancellable *
transfer_cancellable (FpiDeviceGoodix511 *self)
{
  return self->io_cancellable;
}

static void exchange_read_more (FpiSsm *ssm);

static gboolean
exchange_consume_reply (FpiSsm *ssm)
{
  FpiDeviceGoodix511 *self = FPI_DEVICE_GOODIX511 (fpi_ssm_get_device (ssm));
  Goodix511Exchange *exchange = fpi_ssm_get_data (ssm);
  g_autoptr(GError) error = NULL;
  gsize packet_len;
  guint8 type;

  if (self->rx_buffer->len < 4)
    return FALSE;

  type = self->rx_buffer->data[0];
  if (type != 0xa0 && type != 0xb0 && type != 0xb2)
    {
      fpi_ssm_mark_failed (ssm,
                           fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO,
                                                     "Unknown Goodix reply type 0x%02x",
                                                     type));
      return TRUE;
    }

  packet_len = FP_READ_UINT16_LE (self->rx_buffer->data + 1) + 4;
  if (packet_len > GOODIX511_MAX_TRANSFER)
    {
      fpi_ssm_mark_failed (ssm,
                           fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO,
                                                     "Oversized Goodix reply (%" G_GSIZE_FORMAT " bytes)",
                                                     packet_len));
      return TRUE;
    }
  if (self->rx_buffer->len < packet_len)
    return FALSE;

  if (!goodix_tls_validate_container (self->rx_buffer->data,
                                      packet_len, type, &error))
    {
      fpi_ssm_mark_failed (ssm, g_steal_pointer (&error));
      return TRUE;
    }

  g_ptr_array_add (self->last_replies,
                   g_byte_array_new_take (g_memdup2 (self->rx_buffer->data,
                                                     packet_len),
                                          packet_len));
  g_byte_array_remove_range (self->rx_buffer, 0, packet_len);
  exchange->replies_received++;

  if (exchange->replies_received == exchange->reply_count)
    {
      if (self->rx_buffer->len)
        {
          fp_warn ("511: discarding %u unexpected bytes after reply",
                   self->rx_buffer->len);
          g_byte_array_set_size (self->rx_buffer, 0);
        }
      fpi_ssm_mark_completed (ssm);
    }
  else
    exchange_read_more (ssm);

  return TRUE;
}

static void
exchange_read_cb (FpiUsbTransfer *transfer,
                  FpDevice       *device,
                  gpointer        user_data,
                  GError         *error)
{
  FpiDeviceGoodix511 *self = FPI_DEVICE_GOODIX511 (device);

  if (error)
    {
      g_byte_array_set_size (self->rx_buffer, 0);
      fpi_ssm_mark_failed (transfer->ssm, error);
      return;
    }
  if (transfer->actual_length <= 0)
    {
      g_byte_array_set_size (self->rx_buffer, 0);
      fpi_ssm_mark_failed (transfer->ssm,
                           fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO,
                                                     "Empty Goodix USB reply"));
      return;
    }

  g_byte_array_append (self->rx_buffer, transfer->buffer,
                       transfer->actual_length);
  if (!exchange_consume_reply (transfer->ssm))
    exchange_read_more (transfer->ssm);
}

static void
exchange_read_more (FpiSsm *ssm)
{
  FpiDeviceGoodix511 *self = FPI_DEVICE_GOODIX511 (fpi_ssm_get_device (ssm));
  FpiUsbTransfer *transfer;

  if (exchange_consume_reply (ssm))
    return;

  transfer = fpi_usb_transfer_new (FP_DEVICE (self));
  fpi_usb_transfer_fill_bulk (transfer, self->bulk_in,
                              GOODIX511_MAX_TRANSFER);
  transfer->ssm = ssm;
  transfer->short_is_error = FALSE;
  fpi_usb_transfer_submit (transfer, GOODIX511_USB_TIMEOUT,
                           transfer_cancellable (self),
                           exchange_read_cb, NULL);
}

enum exchange_states
{
  EXCHANGE_WRITE,
  EXCHANGE_READ,
  EXCHANGE_NUM_STATES,
};

static void
exchange_write_cb (FpiUsbTransfer *transfer,
                   FpDevice       *device,
                   gpointer        user_data,
                   GError         *error)
{
  if (error)
    fpi_ssm_mark_failed (transfer->ssm, error);
  else
    fpi_ssm_next_state (transfer->ssm);
}

static void
exchange_run_state (FpiSsm *ssm, FpDevice *device)
{
  Goodix511Exchange *exchange = fpi_ssm_get_data (ssm);

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case EXCHANGE_WRITE:
      {
        FpiUsbTransfer *transfer = fpi_usb_transfer_new (device);
        gsize length = MIN ((gsize) 64, exchange->packet->len);

        fpi_usb_transfer_fill_bulk_full (
          transfer, FPI_DEVICE_GOODIX511 (device)->bulk_out,
          g_memdup2 (exchange->packet->data, length), length, g_free);
        transfer->ssm = ssm;
        transfer->short_is_error = TRUE;
        fpi_usb_transfer_submit (transfer, GOODIX511_USB_TIMEOUT,
                                 transfer_cancellable (
                                   FPI_DEVICE_GOODIX511 (device)),
                                 exchange_write_cb, NULL);
        break;
      }
    case EXCHANGE_READ:
      if (exchange->reply_count == 0)
        fpi_ssm_mark_completed (ssm);
      else
        exchange_read_more (ssm);
      break;
    default:
      g_assert_not_reached ();
    }
}

static void
start_exchange (FpiSsm    *parent,
                GByteArray *packet,
                guint       reply_count)
{
  FpiDeviceGoodix511 *self =
    FPI_DEVICE_GOODIX511 (fpi_ssm_get_device (parent));
  Goodix511Exchange *exchange = g_new0 (Goodix511Exchange, 1);
  FpiSsm *child;

  exchange->packet = g_byte_array_ref (packet);
  exchange->reply_count = reply_count;
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  self->last_replies = g_ptr_array_new_with_free_func (
    (GDestroyNotify) g_byte_array_unref);

  child = fpi_ssm_new (FP_DEVICE (self), exchange_run_state,
                       EXCHANGE_NUM_STATES);
  fpi_ssm_set_data (child, exchange, (GDestroyNotify) exchange_free);
  fpi_ssm_start_subsm (parent, child);
}

static void
start_command (FpiSsm       *parent,
               guint8         command,
               const guint8  *payload,
               gsize          payload_len,
               guint          reply_count)
{
  g_autoptr(GByteArray) packet =
    goodix_tls_build_command (command, payload, payload_len);
  start_exchange (parent, packet, reply_count);
}

static gboolean
check_command_replies (FpiDeviceGoodix511 *self,
                       guint8              command,
                       guint               reply_count,
                       const guint8      **response,
                       gsize              *response_len,
                       GError            **error)
{
  const guint8 *payload;
  gsize payload_len;
  GByteArray *reply;

  if (!self->last_replies || self->last_replies->len != reply_count)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                          "Unexpected number of Goodix command replies");
      return FALSE;
    }
  reply = g_ptr_array_index (self->last_replies, 0);
  if (!goodix_tls_parse_command_ack (reply->data, reply->len,
                                     command, error))
    return FALSE;

  if (reply_count == 2)
    {
      reply = g_ptr_array_index (self->last_replies, 1);
      if (!goodix_tls_parse_command_reply (reply->data, reply->len, command,
                                           &payload, &payload_len, error))
        return FALSE;
      if (response)
        *response = payload;
      if (response_len)
        *response_len = payload_len;
    }

  return TRUE;
}

static GByteArray *
build_nop_preamble (void)
{
  GByteArray *packet;
  guint8 buf[64] = { 0 };

  /* Same as goodix55x4: outer 0xa0 packet, NOP inner command, inner
   * checksum byte replaced by 0x88. */
  buf[0] = 0xa0;
  buf[1] = 8;
  buf[2] = 0;
  buf[3] = (guint8) (buf[0] + buf[1] + buf[2]);
  buf[4] = 0x00;
  buf[5] = 0x05;
  buf[6] = 0x00;
  memcpy (buf + 7, nop_payload, sizeof (nop_payload));
  buf[11] = 0x88;

  packet = g_byte_array_sized_new (sizeof (buf));
  g_byte_array_append (packet, buf, sizeof (buf));
  return packet;
}

/* FDT wire payloads: the survey's fdt_switch_state_mode bytes already
 * begin with the mode byte (0x01) as sent to 0x36; 0x32/0x34 prepend
 * 0x0c/0x0e in place of it (goodix_send_mcu_switch_to_fdt_down/up). */
static GByteArray *
build_fdt_payload (guint8 first_byte)
{
  GByteArray *payload = g_byte_array_new ();
  g_byte_array_append (payload, goodix511_fdt_mode,
                       sizeof (goodix511_fdt_mode));
  payload->data[0] = first_byte;
  return payload;
}

enum open_states
{
  OPEN_NOP_PREAMBLE,
  OPEN_ENABLE_CHIP_SEND,
  OPEN_ENABLE_CHIP_CHECK,
  OPEN_NOP_SEND,
  OPEN_FIRMWARE_SEND,
  OPEN_FIRMWARE_CHECK,
  OPEN_PSK_SEND,
  OPEN_PSK_CHECK,
  OPEN_RESET_SEND,
  OPEN_RESET_CHECK,
  OPEN_IDLE_SEND,
  OPEN_IDLE_CHECK,
  OPEN_OTP_SEND,
  OPEN_OTP_CHECK,
  OPEN_CONFIG_SEND,
  OPEN_CONFIG_CHECK,
  OPEN_POWERDOWN_SEND,
  OPEN_POWERDOWN_CHECK,
  OPEN_TLS_PREPARE,
  OPEN_TLS_CONNECT_SEND,
  OPEN_TLS_CONNECT_PROCESS,
  OPEN_TLS_FINISH_PROCESS,
  OPEN_TLS_SETTLE,
  OPEN_OTP_WRITE_1,
  OPEN_OTP_WRITE_2,
  OPEN_OTP_WRITE_3,
  OPEN_OTP_WRITE_4,
  OPEN_NUM_STATES,
};

static gboolean
check_firmware (FpiDeviceGoodix511 *self,
                GError             **error)
{
  const guint8 *payload;
  gsize payload_len;
  g_autofree char *firmware = NULL;

  if (!check_command_replies (self, 0xa8, 2, &payload, &payload_len, error))
    return FALSE;
  if (payload_len == 0)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "511 firmware response is empty");
      return FALSE;
    }

  firmware = g_strndup ((const char *) payload, payload_len);
  if (strcmp (firmware, GOODIX511_FIRMWARE_VERSION) != 0)
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                   "Invalid 511 firmware: \"%s\"", firmware);
      return FALSE;
    }
  fp_dbg ("511 firmware: %s", firmware);
  return TRUE;
}

static gboolean
check_psk_read (FpiDeviceGoodix511 *self,
                GError             **error)
{
  const guint8 *payload;
  gsize payload_len;
  guint32 flags;
  guint32 length;

  if (!check_command_replies (self, 0xe4, 2,
                              &payload, &payload_len, error))
    return FALSE;
  /* Reply: status byte, TLV flags + length (LE), then the stored PSK
   * (survey goodix_receive_preset_psk_read). The fork treats a
   * mismatch as a sanity warning only: flags/PSK are reported, not
   * enforced; the TLS handshake is the real gate. */
  if (payload_len < 1 + 8 || payload[0] != 0x00)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "511 preset PSK read failed");
      return FALSE;
    }
  flags = FP_READ_UINT32_LE (payload + 1);
  length = FP_READ_UINT32_LE (payload + 5);
  if (flags != GOODIX511_PSK_FLAGS)
    fp_warn ("511: unexpected device PSK flags: 0x%08x (expected 0x%08x)",
             flags, GOODIX511_PSK_FLAGS);
  if (length != GOODIX511_PSK_LEN ||
      payload_len != 1 + 8 + length ||
      memcmp (payload + 9, goodix511_psk_0, GOODIX511_PSK_LEN) != 0)
    fp_warn ("511: device PSK differs from the built-in reference");
  return TRUE;
}

static void
open_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix511 *self = FPI_DEVICE_GOODIX511 (device);
  g_autoptr(GError) error = NULL;

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case OPEN_NOP_PREAMBLE:
      start_exchange (ssm, build_nop_preamble (), 0);
      break;

    case OPEN_ENABLE_CHIP_SEND:
      {
        guint8 enable = 1;
        start_command (ssm, 0x96, &enable, 1, 1);
      }
      break;

    case OPEN_ENABLE_CHIP_CHECK:
      if (!check_command_replies (self, 0x96, 1, NULL, NULL, &error))
        goto failure;
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_NOP_SEND:
      start_command (ssm, 0x00, nop_payload, sizeof (nop_payload), 0);
      break;

    case OPEN_FIRMWARE_SEND:
      start_command (ssm, 0xa8, firmware_payload,
                     sizeof (firmware_payload), 2);
      break;

    case OPEN_FIRMWARE_CHECK:
      if (!check_firmware (self, &error))
        goto failure;
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_PSK_SEND:
      {
        /* Preset-PSK read (survey: GOODIX_511_PSK_FLAGS, length 0). */
        guint8 payload[] = { 0x03, 0x00, 0x02, 0xbb, 0x00, 0x00, 0x00, 0x00 };
        start_command (ssm, 0xe4, payload, sizeof (payload), 2);
      }
      break;

    case OPEN_PSK_CHECK:
      if (!check_psk_read (self, &error))
        goto failure;
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_RESET_SEND:
      {
        /* GoodixReset bitfield: reset_sensor=1, soft_reset_mcu=0,
         * sleep_time=20. Packed as { 0x05, 0x14 } on the wire. */
        guint8 reset_payload[] = { 0x05, 0x14 };
        start_command (ssm, 0xa2, reset_payload, sizeof (reset_payload), 2);
      }
      break;

    case OPEN_RESET_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;

        if (!check_command_replies (self, 0xa2, 2,
                                    &payload, &payload_len, &error))
          goto failure;
        /* Reset reply: success byte + LE reset number. */
        if (payload_len != 3 || payload[0] == 0)
          {
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_PROTO,
                                 "511 reset failed");
            goto failure;
          }
        if (FP_READ_UINT16_LE (payload + 1) != GOODIX511_RESET_NUMBER)
          {
            g_set_error (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                         "Invalid 511 reset number: %u",
                         FP_READ_UINT16_LE (payload + 1));
            goto failure;
          }
      }
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_IDLE_SEND:
      {
        guint8 sleep_time = 20;
        start_command (ssm, 0x70, &sleep_time, 1, 1);
      }
      break;

    case OPEN_IDLE_CHECK:
      if (!check_command_replies (self, 0x70, 1, NULL, NULL, &error))
        goto failure;
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_OTP_SEND:
      start_command (ssm, 0xa6, zero_payload, sizeof (zero_payload), 2);
      break;

    case OPEN_OTP_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;

        if (!check_command_replies (self, 0xa6, 2,
                                    &payload, &payload_len, &error))
          goto failure;
        if (payload_len < 64)
          {
            g_set_error (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                         "511 OTP is invalid (len: %" G_GSIZE_FORMAT ")",
                         payload_len);
            goto failure;
          }
        g_clear_pointer (&self->otp, g_free);
        self->otp = g_memdup2 (payload, payload_len);
        self->otp_len = payload_len;
      }
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_CONFIG_SEND:
      start_command (ssm, 0x90, self->config->data,
                     self->config->len, 2);
      break;

    case OPEN_CONFIG_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;

        if (!check_command_replies (self, 0x90, 2,
                                    &payload, &payload_len, &error))
          goto failure;
        if (payload_len == 0 || payload[0] != 0x00)
          {
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_PROTO,
                                 "511 config upload failed");
            goto failure;
          }
      }
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_POWERDOWN_SEND:
      {
        guint8 freq[2];
        FP_WRITE_UINT16_LE (freq, 100);
        start_command (ssm, 0x94, freq, sizeof (freq), 2);
      }
      break;

    case OPEN_POWERDOWN_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;

        if (!check_command_replies (self, 0x94, 2,
                                    &payload, &payload_len, &error))
          goto failure;
        if (payload_len == 0 || payload[0] != 0x00)
          {
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_PROTO,
                                 "511 powerdown scan frequency failed");
            goto failure;
          }
      }
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_TLS_PREPARE:
      g_clear_pointer (&self->tls_session, goodix_tls_session_free);
      self->tls_session = goodix_tls_session_new (
        self->tls_psk, GOODIX_TLS_SESSION_IDENTITY, &error);
      if (!self->tls_session)
        goto failure;
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_TLS_CONNECT_SEND:
      start_command (ssm, 0xd0, zero_payload, sizeof (zero_payload), 2);
      break;

    case OPEN_TLS_CONNECT_PROCESS:
      {
        const guint8 *payload;
        gsize payload_len;
        GByteArray *reply;
        g_autoptr(GByteArray) server_flight = NULL;
        g_autoptr(GByteArray) packet = NULL;

        if (!self->last_replies || self->last_replies->len != 2)
          {
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_PROTO,
                                 "Invalid 511 TLS connect reply count");
            goto failure;
          }
        reply = g_ptr_array_index (self->last_replies, 0);
        if (!goodix_tls_parse_command_ack (reply->data, reply->len,
                                           0xd0, &error))
          goto failure;
        reply = g_ptr_array_index (self->last_replies, 1);
        if (!goodix_tls_parse_tls_reply (reply->data, reply->len,
                                         &payload, &payload_len, &error) ||
            !goodix_tls_session_feed (self->tls_session, payload,
                                      payload_len, &error) ||
            !goodix_tls_session_handshake_step (self->tls_session, &error))
          goto failure;

        server_flight = goodix_tls_session_drain (self->tls_session,
                                                  &error);
        if (!server_flight || server_flight->len == 0)
          {
            if (!error)
              g_set_error_literal (&error, FP_DEVICE_ERROR,
                                   FP_DEVICE_ERROR_PROTO,
                                   "511 TLS produced no server flight");
            goto failure;
          }
        packet = goodix_tls_build_tls (server_flight->data,
                                       server_flight->len);
        start_exchange (ssm, packet, 3);
        break;
      }

    case OPEN_TLS_FINISH_PROCESS:
      {
        g_autoptr(GByteArray) server_flight = NULL;
        g_autoptr(GByteArray) packet = NULL;

        if (!self->last_replies || self->last_replies->len != 3)
          {
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_PROTO,
                                 "Invalid 511 TLS handshake reply count");
            goto failure;
          }

        for (guint i = 0; i < self->last_replies->len; i++)
          {
            GByteArray *reply = g_ptr_array_index (self->last_replies, i);
            const guint8 *payload;
            gsize payload_len;

            if (!goodix_tls_parse_tls_reply (reply->data, reply->len,
                                             &payload, &payload_len, &error) ||
                !goodix_tls_session_feed (self->tls_session, payload,
                                          payload_len, &error) ||
                !goodix_tls_session_handshake_step (self->tls_session,
                                                    &error))
              goto failure;
          }
        if (!goodix_tls_session_is_ready (self->tls_session))
          {
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_PROTO,
                                 "511 TLS handshake did not complete");
            goto failure;
          }

        server_flight = goodix_tls_session_drain (self->tls_session,
                                                  &error);
        if (!server_flight || server_flight->len == 0)
          {
            if (!error)
              g_set_error_literal (&error, FP_DEVICE_ERROR,
                                   FP_DEVICE_ERROR_PROTO,
                                   "511 TLS produced no final flight");
            goto failure;
          }
        packet = goodix_tls_build_tls (server_flight->data,
                                       server_flight->len);
        start_exchange (ssm, packet, 0);
        break;
      }

    case OPEN_TLS_SETTLE:
      fpi_ssm_next_state_delayed (ssm, 10);
      break;

    case OPEN_OTP_WRITE_1:
    case OPEN_OTP_WRITE_2:
    case OPEN_OTP_WRITE_3:
    case OPEN_OTP_WRITE_4:
      {
        /* Survey otp_write_run: bytes 46..49 of the OTP at
         * 0x0220/0x0236/0x0238/0x023a, first value shifted <<4 | 8.
         * Wire: multiples=0, LE address, LE value (6 bytes). */
        static const guint16 otp_write_addrs[] =
          { 0x0220, 0x0236, 0x0238, 0x023a };
        guint state = fpi_ssm_get_cur_state (ssm) - OPEN_OTP_WRITE_1;
        guint8 value[6] = { 0 };
        guint16 data;

        if (!self->otp || self->otp_len < 50)
          {
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_PROTO,
                                 "511 OTP too short for write-back");
            goto failure;
          }
        data = (state == 0) ? (self->otp[46] << 4 | 8) : self->otp[46 + state];
        FP_WRITE_UINT16_LE (value + 1, otp_write_addrs[state]);
        FP_WRITE_UINT16_LE (value + 3, data);
        start_command (ssm, 0x80, value, sizeof (value), 0);
        if (state == 3)
          {
            g_clear_pointer (&self->otp, g_free);
            self->otp_len = 0;
          }
        else
          fpi_ssm_next_state (ssm);
      }
      break;

    default:
      g_assert_not_reached ();
    }

  return;

failure:
  fpi_ssm_mark_failed (ssm, g_steal_pointer (&error));
}

static void release_interface (FpiDeviceGoodix511 *self, GError **error);

static void
open_complete (FpiSsm *ssm, FpDevice *device, GError *error)
{
  FpiDeviceGoodix511 *self = FPI_DEVICE_GOODIX511 (device);

  if (error)
    {
      g_clear_pointer (&self->otp, g_free);
      self->otp_len = 0;
      release_interface (self, NULL);
    }

  fpi_image_device_open_complete (FP_IMAGE_DEVICE (self), error);
}

static gboolean
claim_and_validate_interface (FpiDeviceGoodix511 *self,
                              GError             **error)
{
  GUsbDevice *usb = fpi_device_get_usb_device (FP_DEVICE (self));
  g_autoptr(GPtrArray) interfaces = NULL;
  guint8 interface_number = 0;
  guint8 bulk_in = 0;
  guint8 bulk_out = 0;
  gboolean found = FALSE;

  if (!g_usb_device_set_configuration (usb, 1, error))
    return FALSE;

  interfaces = g_usb_device_get_interfaces (usb, error);
  if (!interfaces)
    return FALSE;

  for (guint i = 0; i < interfaces->len; i++)
    {
      GUsbInterface *interface = g_ptr_array_index (interfaces, i);
      g_autoptr(GPtrArray) endpoints = NULL;
      g_autofree guint8 *addresses = NULL;

      if (!g_usb_interface_get_alternate (interface) ||
          g_usb_interface_get_class (interface) !=
            G_USB_DEVICE_CLASS_VENDOR_SPECIFIC)
        continue;

      endpoints = g_usb_interface_get_endpoints (interface);
      addresses = g_new (guint8, endpoints->len);

      /* Use the same endpoint-selection rule as goodix55x4: the first
       * non-zero IN/OUT bulk address in the vendor interface. */
      for (guint endpoint_index = 0;
           endpoint_index < endpoints->len;
           endpoint_index++)
        {
          GUsbEndpoint *endpoint = g_ptr_array_index (endpoints,
                                                      endpoint_index);
          guint8 address = g_usb_endpoint_get_address (endpoint);
          guint8 *selected = address & 0x80 ? &bulk_in : &bulk_out;

          if ((address & 0x0f) == 0 || *selected != 0)
            continue;
          *selected = address;
        }

      if (!bulk_in || !bulk_out)
        continue;

      interface_number = g_usb_interface_get_number (interface);
      found = TRUE;
      break;
    }

  if (!found)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR,
                           FP_DEVICE_ERROR_NOT_SUPPORTED,
                           "511 USB interface or bulk endpoints are missing");
      return FALSE;
    }

  if (!g_usb_device_claim_interface (usb, interface_number, 0, error))
    return FALSE;
  self->interface_number = interface_number;
  self->bulk_in = bulk_in;
  self->bulk_out = bulk_out;
  self->claimed = TRUE;
  return TRUE;
}

static void release_interface (FpiDeviceGoodix511 *self, GError **error)
{
  if (self->claimed)
    {
      GUsbDevice *usb = fpi_device_get_usb_device (FP_DEVICE (self));
      g_usb_device_release_interface (usb, self->interface_number, 0, error);
      self->claimed = FALSE;
    }
}

static void
dev_open (FpImageDevice *device)
{
  FpiDeviceGoodix511 *self = FPI_DEVICE_GOODIX511 (device);
  g_autoptr(GError) error = NULL;
  const char *psk_file_env;
  gboolean explicit_psk_file;

  psk_file_env = g_getenv (GOODIX511_PSK_FILE_ENV);
  explicit_psk_file = psk_file_env != NULL && *psk_file_env != '\0';

  /* Default: the all-zero vendor PSK (survey fallback). An explicit
   * hex key file (PSK + PMK hash, as in goodix-tls-psk) overrides it;
   * the open sequence's 0xe4 check only warns on a mismatch. */
  memcpy (self->tls_psk, zero_psk, sizeof (self->tls_psk));
  if (explicit_psk_file)
    {
      guint8 hash[GOODIX511_PSK_LEN];
      if (!goodix_tls_psk_load_file (psk_file_env, self->tls_psk, hash,
                                     &error))
        {
          explicit_bzero (hash, sizeof (hash));
          fpi_image_device_open_complete (device,
                                          g_steal_pointer (&error));
          return;
        }
      explicit_bzero (hash, sizeof (hash));
    }

  if (!claim_and_validate_interface (self, &error))
    {
      fpi_image_device_open_complete (device, g_steal_pointer (&error));
      return;
    }

  g_clear_object (&self->io_cancellable);
  g_byte_array_set_size (self->rx_buffer, 0);
  self->calibration_valid = FALSE;

  fpi_ssm_start (fpi_ssm_new (FP_DEVICE (self), open_run_state,
                              OPEN_NUM_STATES),
                open_complete);
}

static void
dev_close (FpImageDevice *device)
{
  FpiDeviceGoodix511 *self = FPI_DEVICE_GOODIX511 (device);

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  explicit_bzero (self->tls_psk, sizeof (self->tls_psk));
  g_clear_pointer (&self->otp, g_free);
  self->otp_len = 0;
  g_clear_object (&self->io_cancellable);
  g_byte_array_set_size (self->rx_buffer, 0);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  goodix511_reset_burst (self);
  release_interface (self, NULL);
  fpi_image_device_close_complete (device, NULL);
}

static void
dev_activate (FpImageDevice *device)
{
  FpiDeviceGoodix511 *self = FPI_DEVICE_GOODIX511 (device);

  /* The 511 flow is press-and-hold after activation; there is no
   * TLS session to re-arm here (the survey opens TLS once, in
   * activate). The SSM open has already established it. */
  self->deactivating = FALSE;
  g_clear_object (&self->io_cancellable);
  self->io_cancellable = g_cancellable_new ();
  fpi_image_device_activate_complete (device, NULL);
}

static void
dev_deactivate (FpImageDevice *device)
{
  FpiDeviceGoodix511 *self = FPI_DEVICE_GOODIX511 (device);

  self->deactivating = TRUE;
  if (!self->scan_ssm)
    {
      goodix511_reset_burst (self);
      fpi_image_device_deactivate_complete (device, NULL);
      return;
    }
  /* The scan SSM observes deactivating at the next frame boundary and
   * completes itself. */
}

static void
dev_cancel (FpDevice *device)
{
  fpi_image_device_deactivate (FP_IMAGE_DEVICE (device), TRUE);
}

/* ---- capture: one 0x20 image request, decrypted via the session ---- */

static void
capture_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix511 *self = FPI_DEVICE_GOODIX511 (device);
  g_autoptr(GError) error = NULL;

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case 0: /* SEND */
      start_command (ssm, 0x20, capture_payload, sizeof (capture_payload), 2);
      break;

    case 1: /* DECRYPT */
      {
        const guint8 *tls_payload;
        gsize tls_len;
        GByteArray *reply;
        g_autoptr(GByteArray) plaintext = g_byte_array_sized_new (
          GOODIX511_RAW_FRAME_SIZE);

        if (!self->last_replies || self->last_replies->len != 2)
          goto invalid_capture;

        reply = g_ptr_array_index (self->last_replies, 0);
        if (!goodix_tls_parse_command_ack (reply->data, reply->len,
                                           0x20, &error))
          goto capture_failure;

        reply = g_ptr_array_index (self->last_replies, 1);
        if (!goodix_tls_parse_image_reply (reply->data, reply->len,
                                           &tls_payload, &tls_len, &error) ||
            !goodix_tls_session_feed (self->tls_session, tls_payload,
                                      tls_len, &error))
          goto capture_failure;

        while (plaintext->len < GOODIX511_RAW_FRAME_SIZE)
          {
            guint8 buffer[GOODIX511_RAW_FRAME_SIZE];
            gssize length = goodix_tls_session_read (
              self->tls_session, buffer,
              GOODIX511_RAW_FRAME_SIZE - plaintext->len, &error);

            if (length > 0)
              {
                g_byte_array_append (plaintext, buffer, length);
                continue;
              }

            if (length == 0)
              {
                g_set_error_literal (&error, FP_DEVICE_ERROR,
                                     FP_DEVICE_ERROR_PROTO,
                                     "Incomplete 511 TLS image record");
                goto capture_failure;
              }

            goto capture_failure;
          }

        if (!goodix_tls_image_unpack_frame (&GOODIX511_GEOMETRY,
                                            plaintext->data,
                                            GOODIX511_PACKED_SIZE,
                                            self->last_frame, &error))
          goto capture_failure;

        fpi_ssm_mark_completed (ssm);
        break;
      }

    invalid_capture:
      g_set_error_literal (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Invalid 511 capture reply count");
    capture_failure:
      fpi_ssm_mark_failed (ssm, g_steal_pointer (&error));
      break;

    default:
      g_assert_not_reached ();
    }
}

/* Capture one frame as a sub-SSM of @parent; the parent's next state
 * runs when the sub-SSM completes, and the decoded frame is in
 * self->last_frame. */
static void
start_capture (FpiSsm *parent)
{
  FpiSsm *child = fpi_ssm_new (fpi_ssm_get_device (parent),
                               capture_run_state, 2);
  fpi_ssm_start_subsm (parent, child);
}

/* ---- image pipeline: ported from goodix5xx.c / goodix511.c ---- */

static FpImage *
crop_frame (guint8 *frame)
{
  FpImage *img = fp_image_new (GOODIX511_WIDTH, GOODIX511_HEIGHT);

  img->flags |= FPI_IMAGE_PARTIAL;
  for (int y = 0; y != GOODIX511_HEIGHT; ++y)
    {
      for (int x = 0; x != GOODIX511_WIDTH; ++x)
        {
          const int idx = x + y * GOODIX511_SCAN_WIDTH;
          img->data[x + y * GOODIX511_WIDTH] = frame[idx];
        }
    }
  return img;
}

/* Squash u16 pixels linearly to 8-bit by global min/max (survey
 * goodixtls5xx_squash_frame_linear). */
static void
squash_frame_linear (guint16 *frame, guint8 *squashed, guint16 frame_size)
{
  guint16 min = 0xffff;
  guint16 max = 0;

  for (guint i = 0; i != frame_size; ++i)
    {
      if (frame[i] < min)
        min = frame[i];
      if (frame[i] > max)
        max = frame[i];
    }

  for (guint i = 0; i != frame_size; ++i)
    {
      if (frame[i] - min == 0 || max - min == 0)
        squashed[i] = 0;
      else
        squashed[i] = (frame[i] - min) * 0xff / (max - min);
    }
}

/* Process the captured frame: abs-diff against the calibration
 * (fdt_up) frame, then min/max squash and the 64x80 crop. */
static FpImage *
process_frame (FpiDeviceGoodix511 *self)
{
  guint16 *frame;
  guint8 *squashed;

  frame = g_new (guint16, GOODIX511_FRAME_SIZE);
  memcpy (frame, self->last_frame, sizeof (guint16) * GOODIX511_FRAME_SIZE);

#if GOODIX511_LSQ_FLAT_FIELD
  /* Opt-in LSQ flat-field (GOODIX511_LSQ_FLAT_FIELD, default 0 in
   * goodix511-profile.h): fit frame ~= a * calibration_img + b, then
   * crop the 8-bit residual from the fit. The fit already stretches
   * the residual to 8 bits, so no squash_frame_linear is applied.
   * Only when a calibration frame exists; otherwise fall through to
   * the raw frame. UNVALIDATED ON HARDWARE — see the profile header. */
  squashed = g_new (guint8, GOODIX511_FRAME_SIZE);
  if (self->calibration_valid)
    goodix_tls_image_flat_field_fit (frame, self->calibration_img,
                                     GOODIX511_FRAME_SIZE, squashed);
  else
    squash_frame_linear (frame, squashed, GOODIX511_FRAME_SIZE);
  g_free (frame);
#else
  if (self->calibration_valid)
    {
      /* Survey linear_subtract_inplace: with max = 0xffff (uint16
       * wrap), src = MAX(0, max - ((max - src) - (max - by))) — i.e.
       * a signed difference clamped at zero. */
      for (guint i = 0; i < GOODIX511_FRAME_SIZE; i++)
        {
          gint diff = (gint) frame[i] - (gint) self->calibration_img[i];
          frame[i] = diff > 0 ? (guint16) diff : 0;
        }
    }

  squashed = g_new (guint8, GOODIX511_FRAME_SIZE);
  squash_frame_linear (frame, squashed, GOODIX511_FRAME_SIZE);
  g_free (frame);
#endif

  {
    FpImage *img = crop_frame (squashed);
    g_free (squashed);
    img->ppmm = GOODIX511_PPMM;
    img->flags |= FPI_IMAGE_COLORS_INVERTED;
    return img;
  }
}

#if GOODIX511_BEST_OF_N
/* 8-bit calibration reference for the first best-of-N frame's MAD
 * score: the calibration frame squashed on its own (no subtraction),
 * cropped like a processed frame. */
static FpImage *
build_calibration_ref (FpiDeviceGoodix511 *self)
{
  guint8 *squashed = g_new (guint8, GOODIX511_FRAME_SIZE);
  FpImage *img;

  squash_frame_linear (self->calibration_img, squashed,
                      GOODIX511_FRAME_SIZE);
  img = crop_frame (squashed);
  g_free (squashed);
  img->ppmm = GOODIX511_PPMM;
  img->flags |= FPI_IMAGE_COLORS_INVERTED;
  return img;
}
#endif

/* Score callback for the best-of-N selector: MAD between this
 * processed 8-bit image and the previous processed frame, or, for
 * the first frame of the burst, against the calibration reference.
 * Higher MAD = more signal than the reference. */
static guint
goodix511_score_mad (FpImage *img, gpointer user_data)
{
  FpiDeviceGoodix511 *self = user_data;
  gsize n = (gsize) img->width * img->height;

  if (self->prev_processed != NULL && self->prev_processed_len == n)
    return goodix_tls_image_mean_abs_diff (img->data,
                                            self->prev_processed, n);
  if (self->burst_ref_img != NULL &&
      self->burst_ref_img->width == img->width &&
      self->burst_ref_img->height == img->height)
    return goodix_tls_image_mean_abs_diff (img->data,
                                            self->burst_ref_img->data, n);
  return 0;
}

static void
goodix511_reset_burst (FpiDeviceGoodix511 *self)
{
  goodix_tls_bestofn_reset (&self->bestofn);
  g_free (self->prev_processed);
  self->prev_processed = NULL;
  self->prev_processed_len = 0;
  g_clear_object (&self->burst_ref_img);
}

enum scan_states
{
  SCAN_QUERY_MCU,
  SCAN_FDT_MODE,
  SCAN_FDT_MODE_CHECK,
  SCAN_FDT_UP,
  SCAN_NAV0,
  SCAN_CALIBRATE_CAPTURE,
  SCAN_CALIBRATE_STASH,
  SCAN_FDT_DOWN,
  SCAN_GET_IMG,
  SCAN_DONE,
  SCAN_NUM_STATES,
};

/* Process one captured frame into the best-of-N burst. Returns TRUE
 * when another capture is needed, FALSE when the burst is done. */
static gboolean
goodix511_deliver_burst_frame (FpiDeviceGoodix511 *self, FpiSsm *ssm)
{
  FpImage *img = process_frame (self);
  guint8 *next_prev = NULL;
  gsize next_len = 0;

  /* Snapshot before offering: the helper may unref @img. */
  if (img != NULL)
    {
      next_len = (gsize) img->width * img->height;
      next_prev = g_memdup2 (img->data, next_len);
    }
  goodix_tls_bestofn_offer (&self->bestofn, img);
  g_free (self->prev_processed);
  self->prev_processed = next_prev;
  self->prev_processed_len = next_len;

  if (goodix_tls_bestofn_need_more (&self->bestofn))
    {
      fpi_ssm_jump_to_state (ssm, SCAN_GET_IMG);
      return TRUE;
    }
  img = goodix_tls_bestofn_claim (&self->bestofn);
  if (img == NULL)
    {
      g_autoptr(GError) error = NULL;
      g_set_error_literal (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "511: best-of-N burst produced no image");
      fpi_ssm_mark_failed (ssm, g_steal_pointer (&error));
      return FALSE;
    }
  fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), FALSE);
#ifdef GOODIX511_USE_TOUCH
  {
    g_autoptr(GError) touch_err = NULL;
    guint nfeats = 0;

    if (!img || !goodix_touch_attach_probe_u8 (img, &GOODIX_TOUCH_PROFILE_511,
                                               img->data, &nfeats, &touch_err))
      {
        fp_dbg ("511 goodix-touch retry (feats=%u%s%s)",
                nfeats, touch_err ? ": " : "",
                touch_err ? touch_err->message : "");
        g_clear_object (&img);
        if (!self->deactivating)
          fpi_image_device_retry_scan (FP_IMAGE_DEVICE (self),
                                       FP_DEVICE_RETRY_CENTER_FINGER);
        fpi_ssm_mark_completed (ssm);
        return FALSE;
      }
  }
#endif /* GOODIX511_USE_TOUCH */
  fpi_image_device_image_captured (FP_IMAGE_DEVICE (self), img);
  fpi_ssm_mark_completed (ssm);
  return FALSE;
}

static void
scan_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix511 *self = FPI_DEVICE_GOODIX511 (device);
  g_autoptr(GError) error = NULL;

  if (self->deactivating)
    {
      fpi_ssm_mark_completed (ssm);
      return;
    }

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case SCAN_QUERY_MCU:
      start_command (ssm, 0xae, query_mcu_payload,
                     sizeof (query_mcu_payload), 2);
      break;

    case SCAN_FDT_MODE:
      {
        g_autoptr(GByteArray) payload = build_fdt_payload (0x01);
        start_command (ssm, 0x36, payload->data, payload->len, 2);
      }
      break;

    case SCAN_FDT_MODE_CHECK:
      if (!check_command_replies (self, 0x36, 2, NULL, NULL, &error))
        goto failure;
      fpi_ssm_next_state (ssm);
      break;

    case SCAN_FDT_UP:
      {
        g_autoptr(GByteArray) payload = build_fdt_payload (0x0e);
        start_command (ssm, 0x34, payload->data, payload->len, 2);
      }
      break;

    case SCAN_NAV0:
      start_command (ssm, 0x50, nav0_payload, sizeof (nav0_payload), 2);
      break;

    case SCAN_CALIBRATE_CAPTURE:
      {
        GoodixTlsCalCacheParams cal_params = {
          .path = GOODIX511_CAL_CACHE_PATH,
          .width = GOODIX511_SCAN_WIDTH,
          .height = GOODIX511_SCAN_HEIGHT,
        };
        g_autoptr(GError) cache_err = NULL;

        if (self->calibration_valid)
          {
            fpi_ssm_jump_to_state (ssm, SCAN_FDT_DOWN);
            break;
          }
        if (goodix_tls_image_cal_cache_load (&cal_params,
                                             self->calibration_img,
                                             &cache_err))
          {
            self->calibration_valid = TRUE;
#if GOODIX511_BEST_OF_N
            g_clear_object (&self->burst_ref_img);
            self->burst_ref_img = build_calibration_ref (self);
#endif
            fp_dbg ("511 loaded cached baseline from %s", cal_params.path);
            fpi_ssm_jump_to_state (ssm, SCAN_FDT_DOWN);
            break;
          }
        g_clear_error (&cache_err);
      }
      start_capture (ssm);
      break;

    case SCAN_CALIBRATE_STASH:
      {
        GoodixTlsCalCacheParams cal_params = {
          .path = GOODIX511_CAL_CACHE_PATH,
          .width = GOODIX511_SCAN_WIDTH,
          .height = GOODIX511_SCAN_HEIGHT,
        };
        g_autoptr(GError) save_err = NULL;

        memcpy (self->calibration_img, self->last_frame,
                sizeof (self->calibration_img));
        self->calibration_valid = TRUE;
        if (!goodix_tls_image_cal_cache_save (&cal_params,
                                              self->calibration_img,
                                              &save_err))
          fp_dbg ("511 could not cache baseline %s: %s",
                  cal_params.path, save_err ? save_err->message : "unknown");
      }
#if GOODIX511_BEST_OF_N
      /* First-frame MAD reference; rebuilt per scan. */
      g_clear_object (&self->burst_ref_img);
      self->burst_ref_img = build_calibration_ref (self);
#endif
      fpi_ssm_next_state (ssm);
      break;

    case SCAN_FDT_DOWN:
      {
        g_autoptr(GByteArray) payload = build_fdt_payload (0x0c);
        start_command (ssm, 0x32, payload->data, payload->len, 2);
      }
      break;

    case SCAN_GET_IMG:
      fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), TRUE);
      start_capture (ssm);
      break;

    case SCAN_DONE:
      if (GOODIX511_BEST_OF_N)
        {
          goodix511_deliver_burst_frame (self, ssm);
        }
      else
        {
          FpImage *img = process_frame (self);
          fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), FALSE);
#ifdef GOODIX511_USE_TOUCH
          {
            g_autoptr(GError) touch_err = NULL;
            guint nfeats = 0;

            if (!img || !goodix_touch_attach_probe_u8 (img, &GOODIX_TOUCH_PROFILE_511,
                                                       img->data, &nfeats, &touch_err))
              {
                fp_dbg ("511 goodix-touch retry (feats=%u%s%s)",
                        nfeats, touch_err ? ": " : "",
                        touch_err ? touch_err->message : "");
                g_clear_object (&img);
                if (!self->deactivating)
                  fpi_image_device_retry_scan (FP_IMAGE_DEVICE (self),
                                               FP_DEVICE_RETRY_CENTER_FINGER);
                fpi_ssm_mark_completed (ssm);
                break;
              }
          }
#endif /* GOODIX511_USE_TOUCH */
          fpi_image_device_image_captured (FP_IMAGE_DEVICE (self), img);
          fpi_ssm_mark_completed (ssm);
        }
      break;

    default:
      g_assert_not_reached ();
    }

  return;

failure:
  fpi_ssm_mark_failed (ssm, g_steal_pointer (&error));
}

static void
scan_complete (FpiSsm *ssm, FpDevice *device, GError *error)
{
  FpiDeviceGoodix511 *self = FPI_DEVICE_GOODIX511 (device);

  self->scan_ssm = NULL;
  if (error)
    fp_err ("511 scan failed: %s", error->message);
  if (self->deactivating)
    {
      fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), FALSE);
      fpi_image_device_deactivate_complete (FP_IMAGE_DEVICE (self), error);
    }
  else if (error)
    fpi_image_device_session_error (FP_IMAGE_DEVICE (self), error);
}

static void
start_scan (FpiDeviceGoodix511 *self)
{
  if (self->scan_ssm || self->deactivating)
    return;
#if GOODIX511_BEST_OF_N
  goodix511_reset_burst (self);
  goodix_tls_bestofn_init (&self->bestofn,
                            GOODIX511_FRAMES_PER_TOUCH,
                            goodix511_score_mad, self);
#endif
  self->scan_ssm = fpi_ssm_new (FP_DEVICE (self), scan_run_state,
                                SCAN_NUM_STATES);
  fpi_ssm_start (self->scan_ssm, scan_complete);
}

static void
dev_change_state (FpImageDevice *device,
                  FpiImageDeviceState state)
{
  FpiDeviceGoodix511 *self = FPI_DEVICE_GOODIX511 (device);

  self->state = state;
  switch (state)
    {
    case FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_ON:
    case FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_OFF:
    case FPI_IMAGE_DEVICE_STATE_CAPTURE:
      start_scan (self);
      break;
    case FPI_IMAGE_DEVICE_STATE_INACTIVE:
    case FPI_IMAGE_DEVICE_STATE_ACTIVATING:
    case FPI_IMAGE_DEVICE_STATE_IDLE:
    case FPI_IMAGE_DEVICE_STATE_DEACTIVATING:
      break;
    }
}

static const FpIdEntry id_table[] = {
  { .vid = 0x27c6, .pid = 0x5110 },
  { .vid = 0x27c6, .pid = 0x5117 },
  { .vid = 0, .pid = 0, .driver_data = 0 },
};

static void
fpi_device_goodix511_init (FpiDeviceGoodix511 *self)
{
  self->rx_buffer = g_byte_array_new ();
  self->config = g_byte_array_new ();
  g_byte_array_append (self->config, goodix511_config,
                       sizeof (goodix511_config));
  self->state = FPI_IMAGE_DEVICE_STATE_INACTIVE;
  goodix_tls_bestofn_init (&self->bestofn,
                           GOODIX511_FRAMES_PER_TOUCH,
                           goodix511_score_mad, self);
}

static void
fpi_device_goodix511_finalize (GObject *object)
{
  FpiDeviceGoodix511 *self = FPI_DEVICE_GOODIX511 (object);

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  g_clear_object (&self->io_cancellable);
  g_clear_pointer (&self->rx_buffer, g_byte_array_unref);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  g_clear_pointer (&self->config, g_byte_array_unref);
  g_clear_pointer (&self->otp, g_free);
  self->otp_len = 0;
  goodix511_reset_burst (self);

  G_OBJECT_CLASS (fpi_device_goodix511_parent_class)->finalize (object);
}

static void
fpi_device_goodix511_class_init (FpiDeviceGoodix511Class *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  FpDeviceClass *device_class = FP_DEVICE_CLASS (klass);
  FpImageDeviceClass *image_class = FP_IMAGE_DEVICE_CLASS (klass);

  object_class->finalize = fpi_device_goodix511_finalize;

  device_class->id = FP_COMPONENT;
  device_class->full_name = "Goodix 27c6:5110 / 27c6:5117";
  device_class->type = FP_DEVICE_TYPE_USB;
  device_class->id_table = id_table;
#ifdef GOODIX511_USE_TOUCH
  device_class->nr_enroll_stages = GOODIX_TOUCH_PROFILE_511.enroll_max_frames;
#else
  device_class->nr_enroll_stages = 20;
#endif /* GOODIX511_USE_TOUCH */
  device_class->scan_type = FP_SCAN_TYPE_PRESS;

  image_class->bz3_threshold = 24;
#ifdef GOODIX511_USE_TOUCH
  image_class->algorithm = FPI_PRINT_GOODIX_TOUCH;
#elif defined(HAVE_SIGFM)
  image_class->algorithm = FPI_PRINT_SIGFM;
#endif /* GOODIX511_USE_TOUCH / HAVE_SIGFM */
  image_class->img_width = GOODIX511_WIDTH;
  image_class->img_height = GOODIX511_HEIGHT;

  image_class->img_open = dev_open;
  image_class->img_close = dev_close;
  image_class->activate = dev_activate;
  image_class->change_state = dev_change_state;
  image_class->deactivate = dev_deactivate;
  device_class->cancel = dev_cancel;

  fpi_device_class_auto_initialize_features (device_class);
}
