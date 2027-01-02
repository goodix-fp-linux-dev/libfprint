/*
 * Goodix 27c6:5503 driver.
 *
 * Port of the community goodixtls5503 driver onto the shared
 * goodix-tls-* cores (proto, psk, session, image). The open sequence,
 * TLS pump and USB exchange follow goodix55x4.c / goodix55a2.c; the
 * scan flow follows the original goodix5503.c + goodix5xx.c touch
 * capture: FDT mode, empty-frame calibration, FDT down, one 64x80
 * image (calibration-subtracted, min-max squashed), FDT up.
 *
 * The 5503 is a touch sensor (FP_SCAN_TYPE_PRESS), unlike the 55x4
 * swipe. The original activate sequence runs pre-TLS (flush, NOP,
 * firmware, preset-PSK read, reset, NOP, OTP, POV check) and then
 * config upload + set-drv-state twice + POV image only after the TLS
 * handshake, because the 5503 rejects image requests when the MCU
 * config is uploaded before TLS.
 *
 * UNVALIDATED ON HARDWARE: no 5503 device or capture exists in this
 * tree. All constants are carried over from the original driver
 * unmodified. Opt-in only.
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
#define FP_COMPONENT "goodix5503"

#include "drivers_api.h"
#include "goodix5503.h"
#include "goodix5503-profile.h"
#include "goodix-tls-image.h"
#include "goodix-tls-proto.h"
#include "goodix-tls-psk.h"
#include "goodix-tls-session.h"
#ifdef GOODIX5503_USE_TOUCH
#include "goodix-touch/goodix-touch-driver.h"
#endif /* GOODIX5503_USE_TOUCH */

#include "fpi-byte-utils.h"
#include "fpi-device.h"
#include "fpi-log.h"
#include "fp-image-device-private.h"

#include <string.h>

#define GOODIX5503_MAX_TRANSFER 32768
#define GOODIX5503_USB_TIMEOUT 3000
#define GOODIX5503_PPMM (500.0 / 25.4)

/* Firmware accepted by the original (driver_5503.py): factory key
 * installs report GF3208_..., re-keyed units GF3258_... */
#define GOODIX5503_FW_PREFIX "GF32"
#define GOODIX5503_FW_SUFFIX "RTSEC_APP"

/* FDT reply: 4-byte header + 6 LE 16-bit zone values. A finger-up
 * must raise the mean by at least this much over the finger-down
 * reading, or the up is spurious (original goodix5xx.c). */
#define GOODIX5503_FDT_ZONES 6
#define GOODIX5503_FDT_REPLY_LEN (4 + 2 * GOODIX5503_FDT_ZONES)
#define GOODIX5503_FDT_UP_MIN_RISE 40
#define GOODIX5503_FDT_UP_RETRY_MS 50

/* The zero-PSK PMK hash (profile constant). The original hardcodes
 * the zero PSK; this port accepts a key file via GOODIX5503_PSK_FILE,
 * defaulting to the zero PSK (see dev_open). */
#define GOODIX5503_PSK_FILE_ENV "GOODIX5503_PSK_FILE"

typedef struct
{
  GByteArray *packet;
  gsize       write_offset;
  guint       reply_count;
  guint       replies_received;
} Goodix5503Exchange;

struct _FpiDeviceGoodix5503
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
  guint8 tls_psk[GOODIX5503_PSK_LEN];
  guint8 expected_pmk_hash[GOODIX5503_PSK_LEN];

  /* Calibration (empty) frame captured in FDT mode, subtracted from
   * the finger frame (original goodix5xx.c). */
  guint16 calibration_img[GOODIX5503_FRAME_SIZE];
  gboolean have_calibration;
  guint16 last_frame[GOODIX5503_FRAME_SIZE];

  /* FDT down mean, for the finger-up rise verification. */
  guint fdt_down_mean;
  gboolean have_fdt_down;
};

G_DECLARE_FINAL_TYPE (FpiDeviceGoodix5503, fpi_device_goodix5503, FPI,
                      DEVICE_GOODIX5503, FpImageDevice)
G_DEFINE_TYPE (FpiDeviceGoodix5503, fpi_device_goodix5503,
               FP_TYPE_IMAGE_DEVICE)


static const guint8 zero_payload[] = { 0x00, 0x00 };
static const guint8 firmware_payload[] = { 0x00, 0x00 };
static const guint8 driver_state_payload[] = { 0x01, 0x00 };
static const guint8 nop_payload[] = { 0x00, 0x00, 0x00, 0x00 };

static void exchange_free (Goodix5503Exchange *exchange)
{
  g_clear_pointer (&exchange->packet, g_byte_array_unref);
  g_free (exchange);
}

static GCancellable *
transfer_cancellable (FpiDeviceGoodix5503 *self)
{
  return self->io_cancellable;
}

static void exchange_read_more (FpiSsm *ssm);

static gboolean
exchange_consume_reply (FpiSsm *ssm)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (fpi_ssm_get_device (ssm));
  Goodix5503Exchange *exchange = fpi_ssm_get_data (ssm);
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
  if (packet_len > GOODIX5503_MAX_TRANSFER)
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
          fp_warn ("5503: discarding %" G_GSIZE_FORMAT
                   " unexpected bytes after reply",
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
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (device);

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
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (fpi_ssm_get_device (ssm));
  FpiUsbTransfer *transfer;

  if (exchange_consume_reply (ssm))
    return;

  transfer = fpi_usb_transfer_new (FP_DEVICE (self));
  fpi_usb_transfer_fill_bulk (transfer, self->bulk_in,
                              GOODIX5503_MAX_TRANSFER);
  transfer->ssm = ssm;
  transfer->short_is_error = FALSE;
  fpi_usb_transfer_submit (transfer, GOODIX5503_USB_TIMEOUT,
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
  Goodix5503Exchange *exchange = fpi_ssm_get_data (ssm);

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case EXCHANGE_WRITE:
      {
        FpiUsbTransfer *transfer = fpi_usb_transfer_new (device);
        gsize length = MIN ((gsize) 64, exchange->packet->len);

        fpi_usb_transfer_fill_bulk_full (
          transfer, FPI_DEVICE_GOODIX5503 (device)->bulk_out,
          g_memdup2 (exchange->packet->data, length), length, g_free);
        transfer->ssm = ssm;
        transfer->short_is_error = TRUE;
        fpi_usb_transfer_submit (transfer, GOODIX5503_USB_TIMEOUT,
                                 transfer_cancellable (
                                   FPI_DEVICE_GOODIX5503 (device)),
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
  FpiDeviceGoodix5503 *self =
    FPI_DEVICE_GOODIX5503 (fpi_ssm_get_device (parent));
  Goodix5503Exchange *exchange = g_new0 (Goodix5503Exchange, 1);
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
check_command_replies (FpiDeviceGoodix5503 *self,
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

/* Build an FDT switch payload with the leading 0x0c/0x0e prefix byte,
 * as goodix_send_mcu_switch_to_fdt_down/up did in the original. */
static GByteArray *
build_fdt_payload (guint8 prefix, const guint8 *data, gsize len)
{
  GByteArray *payload = g_byte_array_sized_new (len + 1);
  g_byte_array_append (payload, &prefix, 1);
  g_byte_array_append (payload, data, len);
  return payload;
}

static GByteArray *
build_nop_preamble (void)
{
  GByteArray *packet;
  guint8 buf[64] = { 0 };

  /* Same as goodix55a2: outer 0xa0 packet, NOP inner command, inner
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

enum open_states
{
  OPEN_NOP_PREAMBLE,
  OPEN_ENABLE_CHIP_SEND,
  OPEN_ENABLE_CHIP_CHECK,
  OPEN_NOP_SEND,
  OPEN_FIRMWARE_SEND,
  OPEN_FIRMWARE_CHECK,
  OPEN_PMK_SEND,
  OPEN_PMK_CHECK,
  OPEN_RESET_SEND,
  OPEN_RESET_CHECK,
  OPEN_NOP2_SEND,
  OPEN_OTP_SEND,
  OPEN_OTP_CHECK,
  OPEN_POV_CHECK_SEND,
  OPEN_POV_CHECK_CHECK,
  OPEN_TLS_PREPARE,
  OPEN_TLS_CONNECT_SEND,
  OPEN_TLS_CONNECT_PROCESS,
  OPEN_TLS_FINISH_PROCESS,
  OPEN_TLS_SETTLE,
  OPEN_CONFIG_SEND,
  OPEN_CONFIG_CHECK,
  OPEN_DRV1_SEND,
  OPEN_DRV1_CHECK,
  OPEN_DRV2_SEND,
  OPEN_DRV2_CHECK,
  OPEN_POV_IMAGE_SEND,
  OPEN_POV_IMAGE_CHECK,
  OPEN_NUM_STATES,
};

static gboolean
check_firmware (FpiDeviceGoodix5503 *self,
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
                           "5503 firmware response is empty");
      return FALSE;
    }

  /* Original: exactly GF3208_RTSEC_APP_10062 (factory) or
   * GF3258_RTSEC_APP_10062 (re-keyed). */
  firmware = g_strndup ((const char *) payload, payload_len);
  if (!g_str_has_prefix (firmware, GOODIX5503_FW_PREFIX) ||
      !g_strstr_len (firmware, -1, GOODIX5503_FW_SUFFIX))
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                  "Invalid 5503 firmware: \"%s\"", firmware);
      return FALSE;
    }
  fp_dbg ("5503 firmware: %s", firmware);
  return TRUE;
}

static void
open_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (device);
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

    case OPEN_PMK_SEND:
      {
        /* Preset-PSK read: 0xe4 with the TLV 0xbb020007, 32-byte PSK. */
        guint8 payload[] = { 0x07, 0x00, 0x02, 0xbb, 0x00, 0x00, 0x00, 0x00 };
        start_command (ssm, 0xe4, payload, sizeof (payload), 2);
      }
      break;

    case OPEN_PMK_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;

        if (!check_command_replies (self, 0xe4, 2,
                                    &payload, &payload_len, &error))
          goto failure;
        if (!goodix_tls_psk_check_pmk_hash (payload, payload_len,
                                            self->expected_pmk_hash, &error))
          {
            if (error)
              goto failure;
            /* Valid reply, wrong hash: fail closed. */
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_NOT_SUPPORTED,
                                 "5503 sensor PSK does not match the expected "
                                 "zero-PSK hash");
            goto failure;
          }
      }
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_RESET_SEND:
      {
        /* reset_sensor | reset_sensor << 2, sleep 20 ms, as sent by
         * goodix-fp-dump. The original does not check a reset number
         * for the 5503; only the success byte is validated. */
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
        if (payload_len != 3 || payload[0] == 0)
          {
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_PROTO,
                                 "5503 reset failed");
            goto failure;
          }
      }
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_NOP2_SEND:
      start_command (ssm, 0x00, nop_payload, sizeof (nop_payload), 0);
      break;

    case OPEN_OTP_SEND:
      start_command (ssm, 0xa6, zero_payload, sizeof (zero_payload), 2);
      break;

    case OPEN_OTP_CHECK:
      if (!check_command_replies (self, 0xa6, 2, NULL, NULL, &error))
        goto failure;
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_POV_CHECK_SEND:
      start_command (ssm, 0xd6, zero_payload, sizeof (zero_payload), 2);
      break;

    case OPEN_POV_CHECK_CHECK:
      if (!check_command_replies (self, 0xd6, 2, NULL, NULL, &error))
        goto failure;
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
                                 "Invalid 5503 TLS connect reply count");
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
                                   "5503 TLS produced no server flight");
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
                                 "Invalid 5503 TLS handshake reply count");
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
                                 "5503 TLS handshake did not complete");
            goto failure;
          }

        server_flight = goodix_tls_session_drain (self->tls_session,
                                                  &error);
        if (!server_flight || server_flight->len == 0)
          {
            if (!error)
              g_set_error_literal (&error, FP_DEVICE_ERROR,
                                   FP_DEVICE_ERROR_PROTO,
                                   "5503 TLS produced no final flight");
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
        /* Original goodixtls5xx_check_config_upload: the reply
         * payload's first byte must be non-zero (success). */
        if (payload_len != 2 || payload[0] == 0)
          {
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_PROTO,
                                 "5503 config upload failed");
            goto failure;
          }
      }
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_DRV1_SEND:
    case OPEN_DRV2_SEND:
      start_command (ssm, 0xc4, driver_state_payload,
                     sizeof (driver_state_payload), 1);
      break;

    case OPEN_DRV1_CHECK:
    case OPEN_DRV2_CHECK:
      if (!check_command_replies (self, 0xc4, 1, NULL, NULL, &error))
        goto failure;
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_POV_IMAGE_SEND:
      start_command (ssm, 0xd2, zero_payload, sizeof (zero_payload), 2);
      break;

    case OPEN_POV_IMAGE_CHECK:
      if (!check_command_replies (self, 0xd2, 2, NULL, NULL, &error))
        goto failure;
      fpi_ssm_next_state (ssm);
      break;

    default:
      g_assert_not_reached ();
    }

  return;

failure:
  fpi_ssm_mark_failed (ssm, g_steal_pointer (&error));
}

static void release_interface (FpiDeviceGoodix5503 *self, GError **error);

static void
open_complete (FpiSsm *ssm, FpDevice *device, GError *error)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (device);

  if (error)
    {
      g_clear_pointer (&self->tls_session, goodix_tls_session_free);
      explicit_bzero (self->tls_psk, sizeof (self->tls_psk));
      release_interface (self, NULL);
    }

  fpi_image_device_open_complete (FP_IMAGE_DEVICE (self), error);
}

static void
release_interface (FpiDeviceGoodix5503 *self, GError **error)
{
  if (self->claimed)
    {
      GUsbDevice *usb = fpi_device_get_usb_device (FP_DEVICE (self));
      g_usb_device_release_interface (usb, self->interface_number, 0, error);
      self->claimed = FALSE;
    }
}

static gboolean
claim_and_validate_interface (FpiDeviceGoodix5503 *self,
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

      /* Use the same endpoint-selection rule as goodix55a2: the first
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
                           "5503 USB interface or bulk endpoints are missing");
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

static void
dev_open (FpImageDevice *device)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (device);
  g_autoptr(GError) error = NULL;
  const char *psk_file_env;
  gboolean explicit_psk_file;

  psk_file_env = g_getenv (GOODIX5503_PSK_FILE_ENV);
  explicit_psk_file = psk_file_env != NULL && *psk_file_env != '\0';

  /* Default: the zero PSK with the reference PMK hash. An explicit
   * key file overrides both. */
  memset (self->tls_psk, 0, sizeof (self->tls_psk));
  memcpy (self->expected_pmk_hash, goodix5503_pmk_hash,
          sizeof (self->expected_pmk_hash));
  if (explicit_psk_file)
    {
      if (!goodix_tls_psk_load_file (psk_file_env, self->tls_psk,
                                    self->expected_pmk_hash, &error))
        {
          fpi_image_device_open_complete (device,
                                          g_steal_pointer (&error));
          return;
        }
    }

  if (!claim_and_validate_interface (self, &error))
    {
      fpi_image_device_open_complete (device, g_steal_pointer (&error));
      return;
    }

  g_clear_object (&self->io_cancellable);
  g_byte_array_set_size (self->rx_buffer, 0);
  self->have_calibration = FALSE;
  self->have_fdt_down = FALSE;

  fpi_ssm_start (fpi_ssm_new (FP_DEVICE (self), open_run_state,
                              OPEN_NUM_STATES),
                open_complete);
}

static void
dev_close (FpImageDevice *device)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (device);

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  explicit_bzero (self->tls_psk, sizeof (self->tls_psk));
  g_clear_object (&self->io_cancellable);
  g_byte_array_set_size (self->rx_buffer, 0);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  release_interface (self, NULL);
  fpi_image_device_close_complete (device, NULL);
}

static void
dev_activate (FpImageDevice *device)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (device);

  if (!self->tls_session || !goodix_tls_session_is_ready (self->tls_session))
    {
      fpi_image_device_activate_complete (
        device,
        fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                  "5503 session is not initialized"));
      return;
    }

  self->deactivating = FALSE;
  g_clear_object (&self->io_cancellable);
  self->io_cancellable = g_cancellable_new ();
  fpi_image_device_activate_complete (device, NULL);
}

static void
dev_deactivate (FpImageDevice *device)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (device);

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

/* ---- image helpers, verbatim from the original goodix5xx.c ---- */

/* Subtraction in the original's inverted domain: src := src - by,
 * saturating at 0 (the original's max - ((max - src) - (max - by))
 * formulation). */
static void
linear_subtract_inplace (guint16 *src, const guint16 *by, guint16 len)
{
  for (guint16 n = 0; n != len; ++n)
    src[n] = src[n] > by[n] ? src[n] - by[n] : 0;
}

/* Min-max linear squash of a 12-bit frame to 8-bit, as in the
 * original goodixtls5xx_squash_frame_linear. */
static void
squash_frame_linear (const guint16 *frame, guint8 *squashed, guint16 frame_size)
{
  guint16 min = 0xffff;
  guint16 max = 0;

  for (guint16 i = 0; i != frame_size; ++i)
    {
      if (frame[i] < min)
        min = frame[i];
      if (frame[i] > max)
        max = frame[i];
    }

  for (guint16 i = 0; i != frame_size; ++i)
    {
      if (frame[i] == min || max == min)
        squashed[i] = 0;
      else
        squashed[i] = (frame[i] - min) * 0xff / (max - min);
    }
}

/* ---- capture: one 0x20 image request, decrypted via the session ---- */

static void
capture_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (device);
  g_autoptr(GError) error = NULL;

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case 0: /* SEND */
      start_command (ssm, 0x20, goodix5503_get_image,
                      GOODIX5503_GET_IMAGE_LEN, 2);
      break;

    case 1: /* DECRYPT */
      {
        const guint8 *tls_payload;
        gsize tls_len;
        GByteArray *reply;
        g_autoptr(GByteArray) plaintext = g_byte_array_sized_new (
          GOODIX5503_PLAINTEXT_SIZE);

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

        while (plaintext->len < GOODIX5503_PLAINTEXT_SIZE)
          {
            guint8 buffer[GOODIX5503_PLAINTEXT_SIZE];
            gssize length = goodix_tls_session_read (
              self->tls_session, buffer,
              GOODIX5503_PLAINTEXT_SIZE - plaintext->len, &error);

            if (length > 0)
              {
                g_byte_array_append (plaintext, buffer, length);
                continue;
              }

            if (length == 0)
              {
                g_set_error_literal (&error, FP_DEVICE_ERROR,
                                     FP_DEVICE_ERROR_PROTO,
                                     "Incomplete 5503 TLS image record");
                goto capture_failure;
              }

            goto capture_failure;
          }

        if (!goodix_tls_image_unpack_frame (&GOODIX5503_GEOMETRY,
                                            plaintext->data,
                                            GOODIX5503_PACKED_FRAME_SIZE,
                                            self->last_frame, &error))
          goto capture_failure;

        fpi_ssm_mark_completed (ssm);
        break;
      }

    invalid_capture:
      g_set_error_literal (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Invalid 5503 capture reply count");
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

/* Mean of the 6 LE 16-bit FDT zone values in a reply payload, or
 * FALSE if the reply is too short (original goodix5xx.c). */
static gboolean
fdt_reply_mean (const guint8 *data, gsize len, guint *mean)
{
  guint sum = 0;

  if (!data || len < GOODIX5503_FDT_REPLY_LEN)
    return FALSE;
  for (int i = 0; i < GOODIX5503_FDT_ZONES; i++)
    sum += data[4 + 2 * i] | (data[5 + 2 * i] << 8);
  *mean = sum / GOODIX5503_FDT_ZONES;
  return TRUE;
}

enum scan_states
{
  SCAN_FDT_MODE,
  SCAN_FDT_MODE_CHECK,
  SCAN_CALIBRATE,
  SCAN_CALIBRATE_STASH,
  SCAN_FDT_DOWN,
  SCAN_FDT_DOWN_CHECK,
  SCAN_GET_IMG,
  SCAN_PROCESS,
  SCAN_FDT_UP,
  SCAN_FDT_UP_CHECK,
  SCAN_DONE,
  SCAN_NUM_STATES,
};

static void
scan_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (device);
  g_autoptr(GError) error = NULL;

  if (self->deactivating)
    {
      fpi_ssm_mark_completed (ssm);
      return;
    }

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case SCAN_FDT_MODE:
      start_command (ssm, 0x36, goodix5503_fdt_mode,
                     GOODIX5503_FDT_MODE_LEN, 2);
      break;

    case SCAN_FDT_MODE_CHECK:
      if (!check_command_replies (self, 0x36, 2, NULL, NULL, &error))
        goto failure;
      fpi_ssm_next_state (ssm);
      break;

    case SCAN_CALIBRATE:
      /* Empty-frame calibration (original calibrate_run, skipping the
       * nav-0 steps: skip_nav_calibration). */
      start_capture (ssm);
      break;

    case SCAN_CALIBRATE_STASH:
      memcpy (self->calibration_img, self->last_frame,
              sizeof (self->calibration_img));
      self->have_calibration = TRUE;
      fpi_ssm_next_state (ssm);
      break;

    case SCAN_FDT_DOWN:
      {
        g_autoptr(GByteArray) payload =
          build_fdt_payload (0x0c, goodix5503_fdt_down,
                             GOODIX5503_FDT_DOWN_LEN);
        start_command (ssm, 0x32, payload->data, payload->len, 2);
      }
      break;

    case SCAN_FDT_DOWN_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;

        if (!check_command_replies (self, 0x32, 2,
                                    &payload, &payload_len, &error))
          goto failure;
        self->have_fdt_down = fdt_reply_mean (payload, payload_len,
                                              &self->fdt_down_mean);
        if (self->have_fdt_down)
          fp_dbg ("5503 finger down, fdt mean 0x%03x", self->fdt_down_mean);
      }
      fpi_ssm_next_state (ssm);
      break;

    case SCAN_GET_IMG:
      fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), TRUE);
      start_capture (ssm);
      break;

    case SCAN_PROCESS:
      {
        guint16 frame[GOODIX5503_FRAME_SIZE];
        guint8 squashed[GOODIX5503_FRAME_SIZE];
        FpImage *img;

        memcpy (frame, self->last_frame, sizeof (frame));
        if (self->have_calibration)
          linear_subtract_inplace (frame, self->calibration_img,
                                   GOODIX5503_FRAME_SIZE);
        squash_frame_linear (frame, squashed, GOODIX5503_FRAME_SIZE);

        img = fp_image_new (GOODIX5503_WIDTH, GOODIX5503_HEIGHT);
        img->flags |= FPI_IMAGE_PARTIAL;
        memcpy (img->data, squashed, sizeof (squashed));
        img->ppmm = GOODIX5503_PPMM;
#ifdef GOODIX5503_USE_TOUCH
        {
          g_autoptr(GError) touch_err = NULL;
          guint nfeats = 0;

          if (!img || !goodix_touch_attach_probe_u8 (img, &GOODIX_TOUCH_PROFILE_5503,
                                                     img->data, &nfeats, &touch_err))
            {
              fp_dbg ("5503 goodix-touch retry (feats=%u%s%s)",
                      nfeats, touch_err ? ": " : "",
                      touch_err ? touch_err->message : "");
              g_clear_object (&img);
              if (!self->deactivating)
                fpi_image_device_retry_scan (FP_IMAGE_DEVICE (self),
                                             FP_DEVICE_RETRY_CENTER_FINGER);
              fpi_ssm_next_state (ssm);
              break;
            }
        }
#endif /* GOODIX5503_USE_TOUCH */
        fpi_image_device_image_captured (FP_IMAGE_DEVICE (self), img);
      }
      fpi_ssm_next_state (ssm);
      break;

    case SCAN_FDT_UP:
      {
        g_autoptr(GByteArray) payload =
          build_fdt_payload (0x0e, goodix5503_fdt_up,
                             GOODIX5503_FDT_UP_LEN);
        start_command (ssm, 0x34, payload->data, payload->len, 2);
      }
      break;

    case SCAN_FDT_UP_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;

        if (!check_command_replies (self, 0x34, 2,
                                    &payload, &payload_len, &error))
          goto failure;
        if (self->have_fdt_down)
          {
            guint up_mean;

            if (fdt_reply_mean (payload, payload_len, &up_mean) &&
                up_mean < self->fdt_down_mean + GOODIX5503_FDT_UP_MIN_RISE)
              {
                /* Spurious finger-up: the sensor still reports a
                 * finger. Retry after a short delay (original
                 * goodix5xx.c). */
                fp_dbg ("5503 ignoring spurious finger-up (fdt mean "
                        "0x%03x, down 0x%03x)", up_mean,
                        self->fdt_down_mean);
                fpi_ssm_jump_to_state_delayed (ssm, SCAN_FDT_UP,
                                               GOODIX5503_FDT_UP_RETRY_MS);
                break;
              }
          }
        self->have_fdt_down = FALSE;
      }
      fpi_ssm_next_state (ssm);
      break;

    case SCAN_DONE:
      fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), FALSE);
      fpi_ssm_mark_completed (ssm);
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
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (device);

  self->scan_ssm = NULL;
  if (error)
    fp_err ("5503 scan failed: %s", error->message);
  if (self->deactivating)
    {
      fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), FALSE);
      fpi_image_device_deactivate_complete (FP_IMAGE_DEVICE (self), error);
    }
  else if (error)
    fpi_image_device_session_error (FP_IMAGE_DEVICE (self), error);
}

static void
start_scan (FpiDeviceGoodix5503 *self)
{
  if (self->scan_ssm || self->deactivating)
    return;
  self->scan_ssm = fpi_ssm_new (FP_DEVICE (self), scan_run_state,
                                SCAN_NUM_STATES);
  fpi_ssm_start (self->scan_ssm, scan_complete);
}

static void
dev_change_state (FpImageDevice *device,
                  FpiImageDeviceState state)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (device);

  self->state = state;
  switch (state)
    {
    case FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_ON:
    case FPI_IMAGE_DEVICE_STATE_CAPTURE:
      start_scan (self);
      break;
    case FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_OFF:
    case FPI_IMAGE_DEVICE_STATE_INACTIVE:
    case FPI_IMAGE_DEVICE_STATE_ACTIVATING:
    case FPI_IMAGE_DEVICE_STATE_IDLE:
    case FPI_IMAGE_DEVICE_STATE_DEACTIVATING:
      break;
    }
}

static const FpIdEntry id_table[] = {
  { .vid = 0x27c6, .pid = 0x5503 },
  { .vid = 0, .pid = 0, .driver_data = 0 },
};

static void
fpi_device_goodix5503_init (FpiDeviceGoodix5503 *self)
{
  self->rx_buffer = g_byte_array_new ();
  self->config = g_byte_array_new ();
  g_byte_array_append (self->config, goodix5503_config,
                       sizeof (goodix5503_config));
  self->state = FPI_IMAGE_DEVICE_STATE_INACTIVE;
}

static void
fpi_device_goodix5503_finalize (GObject *object)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (object);

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  g_clear_object (&self->io_cancellable);
  g_clear_pointer (&self->rx_buffer, g_byte_array_unref);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  g_clear_pointer (&self->config, g_byte_array_unref);

  G_OBJECT_CLASS (fpi_device_goodix5503_parent_class)->finalize (object);
}

static void
fpi_device_goodix5503_class_init (FpiDeviceGoodix5503Class *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  FpDeviceClass *device_class = FP_DEVICE_CLASS (klass);
  FpImageDeviceClass *image_class = FP_IMAGE_DEVICE_CLASS (klass);

  object_class->finalize = fpi_device_goodix5503_finalize;

  device_class->id = FP_COMPONENT;
  device_class->full_name = "Goodix 27c6:5503";
  device_class->type = FP_DEVICE_TYPE_USB;
  device_class->id_table = id_table;
  device_class->scan_type = FP_SCAN_TYPE_PRESS;

  /* Touch sensor: one full frame per scan. */
#ifdef GOODIX5503_USE_TOUCH
  device_class->nr_enroll_stages = GOODIX_TOUCH_PROFILE_5503.enroll_max_frames;
  image_class->algorithm = FPI_PRINT_GOODIX_TOUCH;
#elif defined(HAVE_SIGFM)
  image_class->algorithm = FPI_PRINT_SIGFM;
#endif /* GOODIX5503_USE_TOUCH / HAVE_SIGFM */
  image_class->img_width = GOODIX5503_WIDTH;
  image_class->img_height = GOODIX5503_HEIGHT;

  image_class->img_open = dev_open;
  image_class->img_close = dev_close;
  image_class->activate = dev_activate;
  image_class->change_state = dev_change_state;
  image_class->deactivate = dev_deactivate;
  device_class->cancel = dev_cancel;

  fpi_device_class_auto_initialize_features (device_class);
}
