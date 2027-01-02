/*
 * Goodix 27c6:538d (GF5298) and 27c6:521d (GFUSB_GM168SEC) driver.
 *
 * Port of lbssousa/libfprint branch goodix-538d-sigfm-gtls
 * (goodixtls/goodix53xd.c + goodix52xd.c) onto the shared
 * goodix-tls-* cores (proto, psk, session, image). The USB exchange
 * and TLS pump follow goodix53xd.c; the 0xe4 preset-PSK read, 0xa2
 * reset, OTP, idle and config upload follow the original open
 * sequences, which are identical for both PIDs apart from the
 * firmware string and config blob.
 *
 * Capture differs per PID (see scan_run_state):
 *  - 538d: FDT-down arm, FDT mode, write reg 556, one OTP-patched
 *    0x20 capture; squash_frame_linear + SIGFM matching (the
 *    FpImageDevice SIGFM backend via FPI_PRINT_SIGFM). No NBIS
 *    fallback: with -Dsigfm=disabled, img_open fails.
 *  - 521d: FDT mode, OTP-patched FDT-down (two arms), write reg 556,
 *    then 10 captures assembled with fpi_assemble_frames (NBIS,
 *    the original's algorithm), squash_frame_linear per frame.
 *
 * Both PIDs share geometry (64x80, 6 bytes per 4 pixels, no header /
 * trailer), PSK flags 0xbb020001 and the vendor-default PSK (SHA-256
 * of the all-zero TLS PSK); they differ only in firmware string and
 * two config bytes.
 *
 * UNVALIDATED ON HARDWARE: no 538d or 521d hardware is available.
 * Opt-in only.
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
#define FP_COMPONENT "goodix53xd"

#include "drivers_api.h"
#include "goodix53xd.h"
#include "goodix53xd-profile.h"
#include "goodix-tls-image.h"
#include "goodix-tls-proto.h"
#include "goodix-tls-psk.h"
#include "goodix-tls-session.h"
#ifdef GOODIX53XD_USE_TOUCH
#include "goodix-touch/goodix-touch-driver.h"
#endif /* GOODIX53XD_USE_TOUCH */

#include "fpi-assembling.h"
#include "fpi-byte-utils.h"
#include "fpi-device.h"
#include "fpi-log.h"
#include "fp-image-device-private.h"
#include "fpi-assembling.h"

#include <string.h>

#define GOODIX53XD_MAX_TRANSFER 32768
#define GOODIX53XD_USB_TIMEOUT 3000
#define GOODIX53XD_PPMM (500.0 / 25.4)

#define GOODIX53XD_PSK_FILE_ENV "GOODIX53XD_PSK_FILE"
#define GOODIX53XD_PSK_FILE_DEFAULT "/var/lib/fprint/goodix53xd-psk/psk.hex"

/* Vendor-default TLS PSK (all-zero), matching the original
 * goodix_53xd_tls_psk fallback. */
static const guint8 zero_psk[GOODIX53XD_PSK_LEN] = { 0 };

/* Per-PID profile, selected by driver_data. */
static guint
profile_of (FpiDeviceGoodix53xd *self)
{
  return (guint) fpi_device_get_driver_data (FP_DEVICE (self));
}

static const char *
profile_firmware_version (FpiDeviceGoodix53xd *self)
{
  return profile_of (self) == GOODIX53XD_PROFILE_521D
           ? GOODIX52XD_FIRMWARE_VERSION
           : GOODIX53XD_FIRMWARE_VERSION;
}

static const GoodixTlsImageGeometry *
profile_geometry (FpiDeviceGoodix53xd *self)
{
  return profile_of (self) == GOODIX53XD_PROFILE_521D
           ? &GOODIX52XD_GEOMETRY
           : &GOODIX53XD_GEOMETRY;
}

static gsize
profile_raw_frame_size (FpiDeviceGoodix53xd *self)
{
  return profile_of (self) == GOODIX53XD_PROFILE_521D
           ? GOODIX52XD_RAW_FRAME_SIZE
           : GOODIX53XD_RAW_FRAME_SIZE;
}

static gsize
profile_packed_size (FpiDeviceGoodix53xd *self)
{
  return profile_of (self) == GOODIX53XD_PROFILE_521D
           ? GOODIX52XD_PACKED_SIZE
           : GOODIX53XD_PACKED_SIZE;
}

typedef struct
{
  GByteArray *packet;
  gsize       write_offset;
  guint       reply_count;
  guint       replies_received;
} Goodix53xdExchange;

struct _FpiDeviceGoodix53xd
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
  guint8 tls_psk[GOODIX53XD_PSK_LEN];

  guint16 last_frame[GOODIX53XD_FRAME_SIZE];

  /* 521d: frames captured for assembling (10 per swipe). */
  GSList *frames;
  guint8 *otp;
  gsize otp_len;
};

G_DEFINE_TYPE (FpiDeviceGoodix53xd, fpi_device_goodix53xd,
               FP_TYPE_IMAGE_DEVICE)


static const guint8 zero_payload[] = { 0x00, 0x00 };
static const guint8 firmware_payload[] = { 0x00, 0x00 };
static const guint8 capture_payload[] = { 0x01, 0x00 };
static const guint8 nav0_payload[] = { 0x01, 0x00 };
static const guint8 query_mcu_payload[] = { 0x55, 0x00 };
static const guint8 nop_payload[] = { 0x00, 0x00, 0x00, 0x00 };

static void exchange_free (Goodix53xdExchange *exchange)
{
  g_clear_pointer (&exchange->packet, g_byte_array_unref);
  g_free (exchange);
}

static GCancellable *
transfer_cancellable (FpiDeviceGoodix53xd *self)
{
  return self->io_cancellable;
}

static void exchange_read_more (FpiSsm *ssm);

static gboolean
exchange_consume_reply (FpiSsm *ssm)
{
  FpiDeviceGoodix53xd *self = FPI_DEVICE_GOODIX53XD (fpi_ssm_get_device (ssm));
  Goodix53xdExchange *exchange = fpi_ssm_get_data (ssm);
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
  if (packet_len > GOODIX53XD_MAX_TRANSFER)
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
          fp_warn ("53xd: discarding %u unexpected bytes after reply",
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
  FpiDeviceGoodix53xd *self = FPI_DEVICE_GOODIX53XD (device);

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
  FpiDeviceGoodix53xd *self = FPI_DEVICE_GOODIX53XD (fpi_ssm_get_device (ssm));
  FpiUsbTransfer *transfer;

  if (exchange_consume_reply (ssm))
    return;

  transfer = fpi_usb_transfer_new (FP_DEVICE (self));
  fpi_usb_transfer_fill_bulk (transfer, self->bulk_in,
                              GOODIX53XD_MAX_TRANSFER);
  transfer->ssm = ssm;
  transfer->short_is_error = FALSE;
  fpi_usb_transfer_submit (transfer, GOODIX53XD_USB_TIMEOUT,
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
  Goodix53xdExchange *exchange = fpi_ssm_get_data (ssm);

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case EXCHANGE_WRITE:
      {
        FpiUsbTransfer *transfer = fpi_usb_transfer_new (device);
        gsize length = MIN ((gsize) 64, exchange->packet->len);

        fpi_usb_transfer_fill_bulk_full (
          transfer, FPI_DEVICE_GOODIX53XD (device)->bulk_out,
          g_memdup2 (exchange->packet->data, length), length, g_free);
        transfer->ssm = ssm;
        transfer->short_is_error = TRUE;
        fpi_usb_transfer_submit (transfer, GOODIX53XD_USB_TIMEOUT,
                                 transfer_cancellable (
                                   FPI_DEVICE_GOODIX53XD (device)),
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
  FpiDeviceGoodix53xd *self =
    FPI_DEVICE_GOODIX53XD (fpi_ssm_get_device (parent));
  Goodix53xdExchange *exchange = g_new0 (Goodix53xdExchange, 1);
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
check_command_replies (FpiDeviceGoodix53xd *self,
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
build_fdt_payload (FpiDeviceGoodix53xd *self, guint8 first_byte)
{
  GByteArray *payload = g_byte_array_new ();
  const guint8 *mode = profile_of (self) == GOODIX53XD_PROFILE_521D
                         ? goodix52xd_fdt_mode
                         : goodix53xd_fdt_mode;
  g_byte_array_append (payload, mode, 27);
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
  OPEN_NUM_STATES,
};

static gboolean
check_firmware (FpiDeviceGoodix53xd *self,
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
                           "53xd firmware response is empty");
      return FALSE;
    }

  firmware = g_strndup ((const char *) payload, payload_len);
  if (strcmp (firmware, profile_firmware_version (self)) != 0)
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                   "Invalid firmware: \"%s\" (expected \"%s\")",
                   firmware, profile_firmware_version (self));
      return FALSE;
    }
  fp_dbg ("firmware: %s", firmware);
  return TRUE;
}

static gboolean
check_psk_read (FpiDeviceGoodix53xd *self,
                GError             **error)
{
  const guint8 *payload;
  gsize payload_len;

  if (!check_command_replies (self, 0xe4, 2,
                              &payload, &payload_len, error))
    return FALSE;
  /* The original check_preset_psk_read required flags 0xbb020001,
   * length 32 and the PSK bytes == goodix_53xd_psk_0 (the SHA-256 of
   * the all-zero TLS PSK). The shared helper validates the same
   * wire shape (status + TLV 0xbb020007 + length 0x20 + 32-byte hash)
   * and compares the hash; a valid reply with a different hash fails
   * closed here, as the original did. */
  if (!goodix_tls_psk_check_pmk_hash (payload, payload_len,
                                      goodix53xd_psk_0, error))
    {
      if (!*error)
        g_set_error_literal (error, FP_DEVICE_ERROR,
                             FP_DEVICE_ERROR_PROTO,
                             "preset PSK read did not match the vendor "
                             "default hash");
      return FALSE;
    }
  return TRUE;
}

static void
open_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix53xd *self = FPI_DEVICE_GOODIX53XD (device);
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
        /* Preset-PSK read: flags 0xbb020001 in the request TLV, but
         * the reply is validated as 0xbb020007 PMK hash (see
         * goodix_tls_psk_check_pmk_hash). Payload: flags LE,
         * length 32 LE, offset 0 LE. */
        guint8 payload[12];
        FP_WRITE_UINT32_LE (payload, GOODIX53XD_PSK_FLAGS);
        FP_WRITE_UINT32_LE (payload + 4, GOODIX53XD_PSK_LEN);
        FP_WRITE_UINT32_LE (payload + 8, 0);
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
                                 "53xd reset failed");
            goto failure;
          }
        if (FP_READ_UINT16_LE (payload + 1) != GOODIX53XD_RESET_NUMBER)
          {
            g_set_error (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                         "Invalid 53xd reset number: %u",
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
                         "53xd OTP is invalid (len: %" G_GSIZE_FORMAT ")",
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
                                 "53xd config upload failed");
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
                                 "53xd powerdown scan frequency failed");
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
                                 "Invalid 53xd TLS connect reply count");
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
                                   "53xd TLS produced no server flight");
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
                                 "Invalid 53xd TLS handshake reply count");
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
                                 "53xd TLS handshake did not complete");
            goto failure;
          }

        server_flight = goodix_tls_session_drain (self->tls_session,
                                                  &error);
        if (!server_flight || server_flight->len == 0)
          {
            if (!error)
              g_set_error_literal (&error, FP_DEVICE_ERROR,
                                   FP_DEVICE_ERROR_PROTO,
                                   "53xd TLS produced no final flight");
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


    default:
      g_assert_not_reached ();
    }

  return;

failure:
  fpi_ssm_mark_failed (ssm, g_steal_pointer (&error));
}

static void release_interface (FpiDeviceGoodix53xd *self, GError **error);

static void
open_complete (FpiSsm *ssm, FpDevice *device, GError *error)
{
  FpiDeviceGoodix53xd *self = FPI_DEVICE_GOODIX53XD (device);

  if (error)
    {
      g_clear_pointer (&self->otp, g_free);
      self->otp_len = 0;
      release_interface (self, NULL);
    }

  fpi_image_device_open_complete (FP_IMAGE_DEVICE (self), error);
}

static gboolean
claim_and_validate_interface (FpiDeviceGoodix53xd *self,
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
                           "53xd USB interface or bulk endpoints are missing");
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

static void release_interface (FpiDeviceGoodix53xd *self, GError **error)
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
  FpiDeviceGoodix53xd *self = FPI_DEVICE_GOODIX53XD (device);
  g_autoptr(GError) error = NULL;
  const char *psk_file_env;
  gboolean explicit_psk_file;

  psk_file_env = g_getenv (GOODIX53XD_PSK_FILE_ENV);
  explicit_psk_file = psk_file_env != NULL && *psk_file_env != '\0';

  /* Default: the all-zero vendor PSK (survey fallback). An explicit
   * hex key file (PSK + PMK hash, as in goodix-tls-psk) overrides it;
   * the open sequence's 0xe4 check only warns on a mismatch. */
  memcpy (self->tls_psk, zero_psk, sizeof (self->tls_psk));
  if (explicit_psk_file)
    {
      guint8 hash[GOODIX53XD_PSK_LEN];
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

#if !defined(HAVE_SIGFM) && !defined(GOODIX53XD_USE_TOUCH)
  if (profile_of (self) == GOODIX53XD_PROFILE_538D)
    {
      g_set_error_literal (&error, FP_DEVICE_ERROR,
                           FP_DEVICE_ERROR_NOT_SUPPORTED,
                           "goodix53xd requires SIGFM (-Dsigfm=enabled); "
                           "the 538d has no NBIS fallback");
      fpi_image_device_open_complete (device, g_steal_pointer (&error));
      return;
    }
#endif

  if (!claim_and_validate_interface (self, &error))
    {
      fpi_image_device_open_complete (device, g_steal_pointer (&error));
      return;
    }

  g_clear_object (&self->io_cancellable);
  g_byte_array_set_size (self->rx_buffer, 0);
  g_byte_array_set_size (self->config, 0);
  if (profile_of (self) == GOODIX53XD_PROFILE_521D)
    g_byte_array_append (self->config, goodix52xd_config,
                        sizeof (goodix52xd_config));
  else
    g_byte_array_append (self->config, goodix53xd_config,
                         sizeof (goodix53xd_config));

  fpi_ssm_start (fpi_ssm_new (FP_DEVICE (self), open_run_state,
                              OPEN_NUM_STATES),
                open_complete);
}

static void
dev_close (FpImageDevice *device)
{
  FpiDeviceGoodix53xd *self = FPI_DEVICE_GOODIX53XD (device);

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  explicit_bzero (self->tls_psk, sizeof (self->tls_psk));
  g_clear_pointer (&self->otp, g_free);
  self->otp_len = 0;
  g_clear_object (&self->io_cancellable);
  g_byte_array_set_size (self->rx_buffer, 0);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  release_interface (self, NULL);
  fpi_image_device_close_complete (device, NULL);
}

static void
dev_activate (FpImageDevice *device)
{
  FpiDeviceGoodix53xd *self = FPI_DEVICE_GOODIX53XD (device);

  /* Press-and-hold after activation; TLS is established once, in
   * the open SSM. */
  self->deactivating = FALSE;
  g_clear_object (&self->io_cancellable);
  self->io_cancellable = g_cancellable_new ();
  fpi_image_device_activate_complete (device, NULL);
}

static void
dev_deactivate (FpImageDevice *device)
{
  FpiDeviceGoodix53xd *self = FPI_DEVICE_GOODIX53XD (device);

  self->deactivating = TRUE;
  if (!self->scan_ssm)
    {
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

enum scan_states
{
  /* 538d path */
  SCAN_538D_FDT_DOWN_ARM1,
  SCAN_538D_FDT_DOWN_ARM2,
  SCAN_538D_FDT_MODE,
  SCAN_538D_WRITE_REG,
  SCAN_538D_GET_IMG,
  SCAN_538D_DELIVER,
  /* 521d path */
  SCAN_521D_FDT_MODE,
  SCAN_521D_FDT_DOWN_ARM1,
  SCAN_521D_FDT_DOWN_ARM2,
  SCAN_521D_WRITE_REG,
  SCAN_521D_GET_IMG,
  SCAN_521D_CHECK_MORE,
  SCAN_521D_DELIVER,
  SCAN_NUM_STATES,
};

/* ---- capture: one 0x20 image request, decrypted via the session ---- */

static void
capture_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix53xd *self = FPI_DEVICE_GOODIX53XD (device);
  g_autoptr(GError) error = NULL;

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case 0: /* SEND */
      {
        guint8 payload[10];
        /* Original: {0x41, 0x03, otp[26], 0x00, otp[26]-6, 0x00,
         * otp[45], 0x00, otp[45]-4, 0x00} for 538d; 521d used
         * {0x43, 0x03, otp[26]+6, 0x00, otp[26], 0x00,
         *  otp[45]+6, 0x00, otp[45], 0x00}. */
        if (profile_of (self) == GOODIX53XD_PROFILE_521D)
          {
            payload[0] = 0x43; payload[1] = 0x03;
            payload[2] = self->otp[26] + 6; payload[3] = 0x00;
            payload[4] = self->otp[26];      payload[5] = 0x00;
            payload[6] = self->otp[45] + 6; payload[7] = 0x00;
            payload[8] = self->otp[45];     payload[9] = 0x00;
          }
        else
          {
            payload[0] = 0x41; payload[1] = 0x03;
            payload[2] = self->otp[26];      payload[3] = 0x00;
            payload[4] = self->otp[26] - 6; payload[5] = 0x00;
            payload[6] = self->otp[45];     payload[7] = 0x00;
            payload[8] = self->otp[45] - 4; payload[9] = 0x00;
          }
        start_command (ssm, 0x20, payload, sizeof (payload), 2);
      }
      break;

    case 1: /* DECRYPT */
      {
        const guint8 *tls_payload;
        gsize tls_len;
        GByteArray *reply;
        gsize raw_size = profile_raw_frame_size (self);
        g_autoptr(GByteArray) plaintext = g_byte_array_sized_new (raw_size);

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

        while (plaintext->len < raw_size)
          {
            guint8 buffer[GOODIX53XD_RAW_FRAME_SIZE];
            gssize length = goodix_tls_session_read (
              self->tls_session, buffer,
              raw_size - plaintext->len, &error);

            if (length > 0)
              {
                g_byte_array_append (plaintext, buffer, length);
                continue;
              }

            if (length == 0)
              {
                g_set_error_literal (&error, FP_DEVICE_ERROR,
                                     FP_DEVICE_ERROR_PROTO,
                                     "Incomplete 53xd TLS image record");
                goto capture_failure;
              }

            goto capture_failure;
          }

        if (!goodix_tls_image_unpack_frame (profile_geometry (self),
                                            plaintext->data,
                                            profile_packed_size (self),
                                            self->last_frame, &error))
          goto capture_failure;

        if (profile_of (self) == GOODIX53XD_PROFILE_521D)
          {
            self->frames = g_slist_append (self->frames,
                                           g_memdup2 (self->last_frame,
                                                      sizeof (self->last_frame)));
            /* Parent advances to SCAN_521D_CHECK_MORE, which loops
             * back to GET_IMG until CAP_FRAMES frames are stored. */
          }
        fpi_ssm_mark_completed (ssm);
        break;
      }

    invalid_capture:
      g_set_error_literal (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Invalid 53xd capture reply count");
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

/* ---- image pipeline: ported from goodix5xx.c / goodix53xd.c ---- */

/* Squash u16 pixels linearly to 8-bit by global min/max (original
 * squash_frame_linear, elan-derived). Identity crop: scan window ==
 * display window for both PIDs. */
static void
squash_frame_linear (const guint16 *frame, guint8 *squashed, gsize frame_size)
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

static FpImage *
process_frame (FpiDeviceGoodix53xd *self)
{
  g_autofree guint8 *squashed = g_new (guint8, GOODIX53XD_FRAME_SIZE);
  FpImage *img;

  squash_frame_linear (self->last_frame, squashed, GOODIX53XD_FRAME_SIZE);
  img = fp_image_new (GOODIX53XD_WIDTH, GOODIX53XD_HEIGHT);
  memcpy (img->data, squashed, GOODIX53XD_FRAME_SIZE);
  img->ppmm = GOODIX53XD_PPMM;
  img->flags |= FPI_IMAGE_PARTIAL;
  return img;
}


static void
start_scan (FpiDeviceGoodix53xd *self);

static unsigned char
assemble_get_pixel (struct fpi_frame_asmbl_ctx *ctx,
                    struct fpi_frame           *frame,
                    unsigned int                x,
                    unsigned int                y)
{
  (void) ctx;
  return frame->data[x + y * GOODIX52XD_WIDTH];
}

static void
scan_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix53xd *self = FPI_DEVICE_GOODIX53XD (device);
  g_autoptr(GError) error = NULL;
  gint state = fpi_ssm_get_cur_state (ssm);

  if (self->deactivating)
    {
      fpi_ssm_mark_completed (ssm);
      return;
    }

  switch (state)
    {
    case SCAN_538D_FDT_DOWN_ARM1:
      {
        guint8 seq[27] = { 0x8c, 0x01, self->otp[33], 0x01,
                           self->otp[41], 0x01, self->otp[42], 0x01,
                           self->otp[43], 0x01, 0x91, 0x91, 0x8b, 0x8b,
                           0x96, 0x96, 0x91, 0x91, 0x98, 0x98, 0x90, 0x90,
                           0x92, 0x92, 0x88, 0x88, 0x00 };
        start_command (ssm, 0x32, seq, sizeof (seq), 0);
        fpi_ssm_next_state (ssm);
        break;
      }

    case SCAN_538D_FDT_DOWN_ARM2:
      {
        guint8 seq[27] = { 0x8c, 0x01, self->otp[33], 0x01,
                           self->otp[41], 0x01, self->otp[42], 0x01,
                           self->otp[43], 0x01, 0x91, 0x91, 0x8b, 0x8b,
                           0x96, 0x96, 0x91, 0x91, 0x98, 0x98, 0x90, 0x90,
                           0x92, 0x92, 0x88, 0x88, 0x01 };
        start_command (ssm, 0x32, seq, sizeof (seq), 2);
      }
      break;

    case SCAN_538D_FDT_MODE:
      {
        g_autoptr(GByteArray) payload = build_fdt_payload (self, 0x01);
        start_command (ssm, 0x36, payload->data, payload->len, 0);
      }
      break;

    case SCAN_538D_WRITE_REG:
      {
        /* Write reg 556 (0x022c) <- 0x0305 (bytes {0x05, 0x03} LE). */
        guint8 payload[6] = { 0, 0x2c, 0x02, 0x05, 0x03, 0x00 };
        start_command (ssm, 0x80, payload, sizeof (payload), 0);
      }
      break;

    case SCAN_538D_GET_IMG:
      fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), TRUE);
      start_capture (ssm);
      break;

    case SCAN_538D_DELIVER:
      {
        FpImage *img = process_frame (self);
        fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self),
                                               FALSE);
#ifdef GOODIX53XD_USE_TOUCH
        {
          g_autoptr(GError) touch_err = NULL;
          guint nfeats = 0;

          if (!img || !goodix_touch_attach_probe_u8 (img, &GOODIX_TOUCH_PROFILE_53XD,
                                                     img->data, &nfeats, &touch_err))
            {
              fp_dbg ("53xd goodix-touch retry (feats=%u%s%s)",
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
#endif /* GOODIX53XD_USE_TOUCH */
        fpi_image_device_image_captured (FP_IMAGE_DEVICE (self), img);
        fpi_ssm_mark_completed (ssm);
      }
      break;

    case SCAN_521D_FDT_MODE:
      {
        g_autoptr(GByteArray) payload = build_fdt_payload (self, 0x01);
        start_command (ssm, 0x36, payload->data, payload->len, 2);
      }
      break;

    case SCAN_521D_FDT_DOWN_ARM1:
      {
        g_autofree guint8 *down = g_memdup2 (goodix52xd_fdt_down, 39);
        down[2] = self->otp[33];
        down[4] = self->otp[41];
        down[6] = self->otp[42];
        down[8] = self->otp[43];
        down[32] = self->otp[26];
        down[36] = self->otp[45];
        down[30] = down[32] + 6;
        down[34] = down[36] + 6;
        down[26] = 0x00;
        start_command (ssm, 0x32, down, 39, 0);
        fpi_ssm_next_state (ssm);
        break;
      }

    case SCAN_521D_FDT_DOWN_ARM2:
      {
        g_autofree guint8 *down = g_memdup2 (goodix52xd_fdt_down, 39);
        down[2] = self->otp[33];
        down[4] = self->otp[41];
        down[6] = self->otp[42];
        down[8] = self->otp[43];
        down[32] = self->otp[26];
        down[36] = self->otp[45];
        down[30] = down[32] + 6;
        down[34] = down[36] + 6;
        down[26] = 0x01;
        start_command (ssm, 0x32, down, 39, 2);
      }
      break;

    case SCAN_521D_WRITE_REG:
      {
        guint8 payload[6] = { 0, 0x2c, 0x02, 0x05, 0x03, 0x00 };
        start_command (ssm, 0x80, payload, sizeof (payload), 0);
      }
      break;

    case SCAN_521D_GET_IMG:
      fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), TRUE);
      start_capture (ssm);
      break;

    case SCAN_521D_CHECK_MORE:
      if (g_slist_length (self->frames) <= GOODIX52XD_CAP_FRAMES)
        fpi_ssm_jump_to_state (ssm, SCAN_521D_GET_IMG);
      else
        fpi_ssm_next_state (ssm);
      break;


    case SCAN_521D_DELIVER:
      {
        /* Assemble the 10 captured frames (original scan_on_read_img:
         * skip the first frame, process the rest, movement-estimate
         * and assemble into a 64x240 image). */
        GSList *raw_frames = g_slist_nth (self->frames, 1);
        GSList *frames = NULL;
        struct fpi_frame_asmbl_ctx ctx;
        FpImage *img;

        ctx.frame_width = GOODIX52XD_WIDTH;
        ctx.frame_height = GOODIX52XD_HEIGHT;
        ctx.image_width = GOODIX52XD_WIDTH * 3;
        ctx.get_pixel = assemble_get_pixel;
        for (GSList *l = raw_frames; l; l = l->next)
          {
            struct fpi_frame *frame = g_malloc (GOODIX52XD_FRAME_SIZE +
                                                sizeof (struct fpi_frame));
            guint16 *raw = l->data;
            memset (frame, 0, sizeof (struct fpi_frame));
            squash_frame_linear (raw, frame->data, GOODIX52XD_FRAME_SIZE);
            frames = g_slist_append (frames, frame);
          }
        frames = g_slist_reverse (frames);
        fpi_do_movement_estimation (&ctx, frames);
        img = fpi_assemble_frames (&ctx, frames);
        g_slist_free_full (frames, g_free);
        g_slist_free_full (self->frames, g_free);
        self->frames = NULL;
        if (img)
          {
            img->ppmm = GOODIX53XD_PPMM;
            img->flags |= FPI_IMAGE_PARTIAL;
          }
        fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self),
                                               FALSE);
        if (img)
          {
#ifdef GOODIX53XD_USE_TOUCH
            g_autoptr(GError) touch_err = NULL;
            guint nfeats = 0;

            if (!goodix_touch_attach_probe_u8 (img, &GOODIX_TOUCH_PROFILE_53XD,
                                               img->data, &nfeats, &touch_err))
              {
                fp_dbg ("53xd goodix-touch retry (feats=%u%s%s)",
                        nfeats, touch_err ? ": " : "",
                        touch_err ? touch_err->message : "");
                g_object_unref (img);
                if (!self->deactivating)
                  fpi_image_device_retry_scan (FP_IMAGE_DEVICE (self),
                                               FP_DEVICE_RETRY_CENTER_FINGER);
                fpi_ssm_mark_completed (ssm);
                break;
              }
#endif /* GOODIX53XD_USE_TOUCH */
            fpi_image_device_image_captured (FP_IMAGE_DEVICE (self), img);
          }
        fpi_ssm_mark_completed (ssm);
      }
      break;

    default:
      g_assert_not_reached ();
    }

  return;
}

static void
scan_complete (FpiSsm *ssm, FpDevice *device, GError *error)
{
  FpiDeviceGoodix53xd *self = FPI_DEVICE_GOODIX53XD (device);

  self->scan_ssm = NULL;
  if (error)
    fp_err ("53xd scan failed: %s", error->message);
  if (self->deactivating)
    {
      fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), FALSE);
      fpi_image_device_deactivate_complete (FP_IMAGE_DEVICE (self), error);
    }
  else if (error)
    fpi_image_device_session_error (FP_IMAGE_DEVICE (self), error);
}

static void
start_scan (FpiDeviceGoodix53xd *self)
{
  if (self->scan_ssm || self->deactivating)
    return;
  g_slist_free_full (self->frames, g_free);
  self->frames = NULL;
  self->scan_ssm = fpi_ssm_new (FP_DEVICE (self), scan_run_state,
                                SCAN_NUM_STATES);
  fpi_ssm_start (self->scan_ssm, scan_complete);
  if (profile_of (self) == GOODIX53XD_PROFILE_521D)
    fpi_ssm_jump_to_state (self->scan_ssm, SCAN_521D_FDT_MODE);
}

static void
dev_change_state (FpImageDevice *device,
                  FpiImageDeviceState state)
{
  FpiDeviceGoodix53xd *self = FPI_DEVICE_GOODIX53XD (device);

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
  { .vid = 0x27c6, .pid = 0x538d,
    .driver_data = GOODIX53XD_PROFILE_538D },
  { .vid = 0x27c6, .pid = 0x521d,
    .driver_data = GOODIX53XD_PROFILE_521D },
  { .vid = 0, .pid = 0, .driver_data = 0 },
};

static void
fpi_device_goodix53xd_init (FpiDeviceGoodix53xd *self)
{
  self->rx_buffer = g_byte_array_new ();
  self->config = g_byte_array_new ();
  /* Config is picked in dev_open from the claimed PID. */

  self->state = FPI_IMAGE_DEVICE_STATE_INACTIVE;
  self->frames = NULL;
}

static void
fpi_device_goodix53xd_finalize (GObject *object)
{
  FpiDeviceGoodix53xd *self = FPI_DEVICE_GOODIX53XD (object);

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  g_clear_object (&self->io_cancellable);
  g_clear_pointer (&self->rx_buffer, g_byte_array_unref);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  g_clear_pointer (&self->config, g_byte_array_unref);
  g_clear_pointer (&self->otp, g_free);
  self->otp_len = 0;

  G_OBJECT_CLASS (fpi_device_goodix53xd_parent_class)->finalize (object);
}

static void
fpi_device_goodix53xd_class_init (FpiDeviceGoodix53xdClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  FpDeviceClass *device_class = FP_DEVICE_CLASS (klass);
  FpImageDeviceClass *image_class = FP_IMAGE_DEVICE_CLASS (klass);

  object_class->finalize = fpi_device_goodix53xd_finalize;

  device_class->id = FP_COMPONENT;
  device_class->full_name = "Goodix 27c6:538d / 27c6:521d";
  device_class->type = FP_DEVICE_TYPE_USB;
  device_class->id_table = id_table;
#ifdef GOODIX53XD_USE_TOUCH
  device_class->nr_enroll_stages = GOODIX_TOUCH_PROFILE_53XD.enroll_max_frames;
#else
  device_class->nr_enroll_stages = GOODIX53XD_ENROLL_SAMPLES;
#endif /* GOODIX53XD_USE_TOUCH */
  device_class->scan_type = FP_SCAN_TYPE_PRESS;

  image_class->bz3_threshold = GOODIX53XD_BZ3_THRESHOLD;
#ifdef GOODIX53XD_USE_TOUCH
  image_class->algorithm = FPI_PRINT_GOODIX_TOUCH;
#elif defined(HAVE_SIGFM)
  image_class->algorithm = FPI_PRINT_SIGFM;
#endif /* GOODIX53XD_USE_TOUCH / HAVE_SIGFM */
  image_class->img_width = GOODIX53XD_WIDTH;
  image_class->img_height = GOODIX53XD_HEIGHT;

  image_class->img_open = dev_open;
  image_class->img_close = dev_close;
  image_class->activate = dev_activate;
  image_class->change_state = dev_change_state;
  image_class->deactivate = dev_deactivate;
  device_class->cancel = dev_cancel;

  fpi_device_class_auto_initialize_features (device_class);
}
