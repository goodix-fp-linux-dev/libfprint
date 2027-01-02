/*
 * Goodix 27c6:55b4 / 27c6:55a4 / 27c6:5584 (55x4 family) driver.
 *
 * Port of the community goodixtls55x4 driver onto the shared
 * goodix-tls-* cores (proto, psk, session, config, image). The open
 * sequence, TLS pump and USB exchange follow goodix55a2.c; the scan
 * pipeline (empty-frame background, FDT arming, streaming swipe with
 * MAD keep, edge-to-edge stack) follows goodix55x4.c from the fork.
 *
 * UNVALIDATED ON HARDWARE: no 55x4/55b4/55a4 device or capture exists
 * in this tree. The 256-byte config is the 55a2 Windows config
 * (identical bytes to goodix55a2.c's chip_config); reset number,
 * firmware prefix, PSK flags/hash and swipe constants are carried
 * over from the fork unmodified. Opt-in only.
 *
 * Copyright (C) 2021 Alexander Meiler, Matthieu CHARETTE, Alireza S.N.
 * Copyright (C) 2026 Elvin Starry (port)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#define FP_COMPONENT "goodix55x4"

#include "drivers_api.h"
#include "goodix55x4.h"
#include "goodix55x4-profile.h"
#include "goodix-tls-image.h"
#include "goodix-tls-proto.h"
#include "goodix-tls-psk.h"
#include "goodix-tls-session.h"
#ifdef GOODIX55X4_USE_TOUCH
#include "goodix-touch/goodix-touch.h"
#endif /* GOODIX55X4_USE_TOUCH */

#include "fpi-assembling.h"
#include "fpi-byte-utils.h"
#include "fpi-device.h"
#include "fpi-log.h"
#include "fp-image-device-private.h"

#include <string.h>

#define GOODIX55X4_MAX_TRANSFER 32768
#define GOODIX55X4_USB_TIMEOUT 3000
#define GOODIX55X4_PPMM (500.0 / 25.4)

/* Swipe constants, verbatim from the fork's goodix55x4.c. */
#define GOODIX55X4_SWIPE_MIN_FRAMES 12
#define GOODIX55X4_SWIPE_MAX_FRAMES 60
#define GOODIX55X4_SWIPE_WAIT_FRAMES 250
#define GOODIX55X4_SWIPE_STATIC_THRESHOLD 12
#define GOODIX55X4_SWIPE_STATIC_FRAMES 4
#define GOODIX55X4_SWIPE_KEEP_STEP 22
#define GOODIX55X4_FINGER_DROP 350
#define GOODIX55X4_MAX_SCAN_RETRIES 60
#define GOODIX55X4_DUMP_ENV "GOODIX55X4_DUMP_DIR"
#ifdef GOODIX55X4_USE_TOUCH
#define GOODIX55X4_TOUCH_MIN_FEATURES 12u
#define GOODIX55X4_TOUCH_BEST_WINDOW  3u
#define GOODIX55X4_TOUCH_MAX_FRAMES   8u
#endif /* GOODIX55X4_USE_TOUCH */

/* The zero-PSK PMK hash (SHA256 of the KDF chain in the fork). The fork
 * hardcodes the zero PSK; this port accepts a key file via
 * GOODIX55X4_PSK_FILE, defaulting to the zero PSK (see dev_open). */
#define GOODIX55X4_PSK_FILE_ENV "GOODIX55X4_PSK_FILE"
#define GOODIX55X4_PSK_FILE_DEFAULT "/var/lib/fprint/goodix55x4-psk/psk.hex"

typedef struct
{
  GByteArray *packet;
  gsize       write_offset;
  guint       reply_count;
  guint       replies_received;
} Goodix55x4Exchange;

#define GOODIX55X4_CAL_CACHE_PATH "/var/lib/fprint/goodix55x4-calibration.bin"

struct _FpiDeviceGoodix55x4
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
  guint8 tls_psk[GOODIX55X4_PSK_LEN];
  guint8 expected_pmk_hash[GOODIX55X4_PSK_LEN];

  guint16 empty_img[GOODIX55X4_FRAME_SIZE];
  gboolean empty_valid;
  guint16 last_frame[GOODIX55X4_FRAME_SIZE];

  /* Dynamic fdt_down built from the fdt_mode reply baseline. */
  guint8 fdt_down_dyn[26];
  guint8 fdt_down_len;
  gboolean fdt_down_ready;

  GSList *strips;
  guint strips_len;
  guint swipe_frame_idx;
  gboolean finger_seen;
  gboolean finger_moving;
  guint static_count;
  gint baseline_mean;
  guint8 prev_out[GOODIX55X4_OUT_WIDTH * GOODIX55X4_OUT_HEIGHT];
  guint8 last_kept_out[GOODIX55X4_OUT_WIDTH * GOODIX55X4_OUT_HEIGHT];
  gboolean have_kept;
  guint scan_retries;
#ifdef GOODIX55X4_USE_TOUCH
  gboolean          touch_have_best;
  guint8            touch_best_stripe[GOODIX55X4_STRIPE_WIDTH * GOODIX55X4_STRIPE_HEIGHT];
  GoodixTouchProbe *touch_best_probe;
  guint             touch_best_nfeats;
  gint              touch_best_score;
  guint             touch_frame_count;
#endif /* GOODIX55X4_USE_TOUCH */
};

G_DECLARE_FINAL_TYPE (FpiDeviceGoodix55x4, fpi_device_goodix55x4, FPI,
                      DEVICE_GOODIX55X4, FpImageDevice)
G_DEFINE_TYPE (FpiDeviceGoodix55x4, fpi_device_goodix55x4,
               FP_TYPE_IMAGE_DEVICE)


static const guint8 zero_payload[] = { 0x00, 0x00 };
static const guint8 firmware_payload[] = { 0x00, 0x00 };
static const guint8 capture_payload[] = { 0x01, 0x00 };
static const guint8 driver_state_payload[] = { 0x01, 0x00 };
static const guint8 nop_payload[] = { 0x00, 0x00, 0x00, 0x00 };

static void exchange_free (Goodix55x4Exchange *exchange)
{
  g_clear_pointer (&exchange->packet, g_byte_array_unref);
  g_free (exchange);
}

static GCancellable *
transfer_cancellable (FpiDeviceGoodix55x4 *self)
{
  return self->io_cancellable;
}

static void exchange_read_more (FpiSsm *ssm);

static gboolean
exchange_consume_reply (FpiSsm *ssm)
{
  FpiDeviceGoodix55x4 *self = FPI_DEVICE_GOODIX55X4 (fpi_ssm_get_device (ssm));
  Goodix55x4Exchange *exchange = fpi_ssm_get_data (ssm);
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
  if (packet_len > GOODIX55X4_MAX_TRANSFER)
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
          fp_warn ("55x4: discarding %" G_GSIZE_FORMAT
                   " unexpected bytes after reply",
                   (gsize) self->rx_buffer->len);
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
  FpiDeviceGoodix55x4 *self = FPI_DEVICE_GOODIX55X4 (device);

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
  FpiDeviceGoodix55x4 *self = FPI_DEVICE_GOODIX55X4 (fpi_ssm_get_device (ssm));
  FpiUsbTransfer *transfer;

  if (exchange_consume_reply (ssm))
    return;

  transfer = fpi_usb_transfer_new (FP_DEVICE (self));
  fpi_usb_transfer_fill_bulk (transfer, self->bulk_in,
                              GOODIX55X4_MAX_TRANSFER);
  transfer->ssm = ssm;
  transfer->short_is_error = FALSE;
  fpi_usb_transfer_submit (transfer, GOODIX55X4_USB_TIMEOUT,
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
  Goodix55x4Exchange *exchange = fpi_ssm_get_data (ssm);

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case EXCHANGE_WRITE:
      {
        FpiUsbTransfer *transfer = fpi_usb_transfer_new (device);
        gsize length = MIN ((gsize) 64, exchange->packet->len);

        fpi_usb_transfer_fill_bulk_full (
          transfer, FPI_DEVICE_GOODIX55X4 (device)->bulk_out,
          g_memdup2 (exchange->packet->data, length), length, g_free);
        transfer->ssm = ssm;
        transfer->short_is_error = TRUE;
        fpi_usb_transfer_submit (transfer, GOODIX55X4_USB_TIMEOUT,
                                 transfer_cancellable (
                                   FPI_DEVICE_GOODIX55X4 (device)),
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
  FpiDeviceGoodix55x4 *self =
    FPI_DEVICE_GOODIX55X4 (fpi_ssm_get_device (parent));
  Goodix55x4Exchange *exchange = g_new0 (Goodix55x4Exchange, 1);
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
check_command_replies (FpiDeviceGoodix55x4 *self,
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
  OPEN_IDLE_SEND,
  OPEN_IDLE_CHECK,
  OPEN_TLS_PREPARE,
  OPEN_TLS_CONNECT_SEND,
  OPEN_TLS_CONNECT_PROCESS,
  OPEN_TLS_FINISH_PROCESS,
  OPEN_TLS_SETTLE,
  OPEN_CONFIG_SEND,
  OPEN_CONFIG_CHECK,
  OPEN_DRV_SEND,
  OPEN_DRV_CHECK,
  OPEN_NUM_STATES,
};

static gboolean
check_firmware (FpiDeviceGoodix55x4 *self,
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
                           "55x4 firmware response is empty");
      return FALSE;
    }

  /* The fork accepts any GF32xx RTSEC firmware (the 55a2 ships
   * GF3206/GF3208 _10062; the reference 55b4 is GF3268 _10041). */
  firmware = g_strndup ((const char *) payload, payload_len);
  if (!g_str_has_prefix (firmware, "GF32") ||
      !g_strstr_len (firmware, -1, "RTSEC_APP"))
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                  "Invalid 55x4 firmware: \"%s\"", firmware);
      return FALSE;
    }
  fp_dbg ("55x4 firmware: %s", firmware);
  return TRUE;
}

static void
open_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix55x4 *self = FPI_DEVICE_GOODIX55X4 (device);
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
        /* Preset-PSK read: 0xe4 with the fork's TLV 0xbb020007, 32-byte PSK. */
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
            /* Valid reply, wrong hash: fail closed (fork behaviour). */
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_NOT_SUPPORTED,
                                 "55x4 sensor PSK does not match the expected "
                                 "zero-PSK hash");
            goto failure;
          }
      }
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_RESET_SEND:
      {
        /* GoodixReset bitfield: reset_sensor=1, soft_reset_mcu=0,
         * other=1, sleep_time=20. Packed as { 0x05, 0x14 } on the wire. */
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
                                 "55x4 reset failed");
            goto failure;
          }
        if (FP_READ_UINT16_LE (payload + 1) != GOODIX55X4_RESET_NUMBER)
          {
            g_set_error (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                         "Invalid 55x4 reset number: %u",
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
                                 "Invalid 55x4 TLS connect reply count");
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
                                   "55x4 TLS produced no server flight");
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
                                 "Invalid 55x4 TLS handshake reply count");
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
                                 "55x4 TLS handshake did not complete");
            goto failure;
          }

        server_flight = goodix_tls_session_drain (self->tls_session,
                                                  &error);
        if (!server_flight || server_flight->len == 0)
          {
            if (!error)
              g_set_error_literal (&error, FP_DEVICE_ERROR,
                                   FP_DEVICE_ERROR_PROTO,
                                   "55x4 TLS produced no final flight");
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
      if (!check_command_replies (self, 0x90, 2, NULL, NULL, &error))
        goto failure;
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_DRV_SEND:
      start_command (ssm, 0xc4, driver_state_payload,
                     sizeof (driver_state_payload), 1);
      break;

    case OPEN_DRV_CHECK:
      if (!check_command_replies (self, 0xc4, 1, NULL, NULL, &error))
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

static void release_interface (FpiDeviceGoodix55x4 *self, GError **error);

static void
open_complete (FpiSsm *ssm, FpDevice *device, GError *error)
{
  FpiDeviceGoodix55x4 *self = FPI_DEVICE_GOODIX55X4 (device);

  if (error)
    {
      g_clear_pointer (&self->tls_session, goodix_tls_session_free);
      explicit_bzero (self->tls_psk, sizeof (self->tls_psk));
      release_interface (self, NULL);
    }

  fpi_image_device_open_complete (FP_IMAGE_DEVICE (self), error);
}

static void
release_interface (FpiDeviceGoodix55x4 *self, GError **error)
{
  if (self->claimed)
    {
      GUsbDevice *usb = fpi_device_get_usb_device (FP_DEVICE (self));
      g_usb_device_release_interface (usb, self->interface_number, 0, error);
      self->claimed = FALSE;
    }
}

static gboolean
claim_and_validate_interface (FpiDeviceGoodix55x4 *self,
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
                           "55x4 USB interface or bulk endpoints are missing");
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
  FpiDeviceGoodix55x4 *self = FPI_DEVICE_GOODIX55X4 (device);
  g_autoptr(GError) error = NULL;
  const char *psk_file_env;
  gboolean explicit_psk_file;

  psk_file_env = g_getenv (GOODIX55X4_PSK_FILE_ENV);
  explicit_psk_file = psk_file_env != NULL && *psk_file_env != '\0';

  /* Default: the well-known zero PSK with the reference PMK hash. An
   * explicit key file overrides both. */
  memset (self->tls_psk, 0, sizeof (self->tls_psk));
  memcpy (self->expected_pmk_hash, goodix55x4_psk_0,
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
  self->empty_valid = FALSE;

  fpi_ssm_start (fpi_ssm_new (FP_DEVICE (self), open_run_state,
                              OPEN_NUM_STATES),
                open_complete);
}

static void
dev_close (FpImageDevice *device)
{
  FpiDeviceGoodix55x4 *self = FPI_DEVICE_GOODIX55X4 (device);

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
  FpiDeviceGoodix55x4 *self = FPI_DEVICE_GOODIX55X4 (device);

  if (!self->tls_session || !goodix_tls_session_is_ready (self->tls_session))
    {
      fpi_image_device_activate_complete (
        device,
        fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                  "55x4 session is not initialized"));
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
  FpiDeviceGoodix55x4 *self = FPI_DEVICE_GOODIX55X4 (device);

  self->deactivating = TRUE;
  g_slist_free_full (self->strips, g_free);
  self->strips = NULL;
#ifdef GOODIX55X4_USE_TOUCH
  g_clear_pointer (&self->touch_best_probe, goodix_touch_probe_free);
#endif /* GOODIX55X4_USE_TOUCH */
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

/* ---- capture: one 0x20 image request, decrypted via the session ---- */

static void
capture_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix55x4 *self = FPI_DEVICE_GOODIX55X4 (device);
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
          GOODIX55X4_RAW_FRAME_SIZE);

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

        while (plaintext->len < GOODIX55X4_RAW_FRAME_SIZE)
          {
            guint8 buffer[GOODIX55X4_RAW_FRAME_SIZE];
            gssize length = goodix_tls_session_read (
              self->tls_session, buffer,
              GOODIX55X4_RAW_FRAME_SIZE - plaintext->len, &error);

            if (length > 0)
              {
                g_byte_array_append (plaintext, buffer, length);
                continue;
              }

            if (length == 0)
              {
                g_set_error_literal (&error, FP_DEVICE_ERROR,
                                     FP_DEVICE_ERROR_PROTO,
                                     "Incomplete 55x4 TLS image record");
                goto capture_failure;
              }

            goto capture_failure;
          }

        if (!goodix_tls_image_unpack_frame (&GOODIX55X4_GEOMETRY,
                                            plaintext->data,
                                            GOODIX55X4_RAW_FRAME_SIZE,
                                            self->last_frame, &error))
          goto capture_failure;

        fpi_ssm_mark_completed (ssm);
        break;
      }

    invalid_capture:
      g_set_error_literal (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Invalid 55x4 capture reply count");
    capture_failure:
      fpi_ssm_mark_failed (ssm, g_steal_pointer (&error));
      break;

    default:
      g_assert_not_reached ();
    }
}

/* Capture one frame as a sub-SSM of @parent; the parent's next state runs
 * when the sub-SSM completes, and the decoded frame is in self->last_frame. */
static void
start_capture (FpiSsm *parent)
{
  FpiSsm *child = fpi_ssm_new (fpi_ssm_get_device (parent),
                               capture_run_state, 2);
  fpi_ssm_start_subsm (parent, child);
}

/* ---- image pipeline: ported from goodix55x4.c ---- */

/* Build a transposed, per-stripe 5/95-stretched fpi_frame from an OUT
 * buffer (fork's swipe_make_stripe). */
static struct fpi_frame *
make_stripe (const guint8 *out)
{
  const gsize frame_bytes =
      (gsize) GOODIX55X4_STRIPE_WIDTH * GOODIX55X4_STRIPE_HEIGHT;
  struct fpi_frame *stripe =
    g_malloc (sizeof (struct fpi_frame) + frame_bytes);
  const gsize px =
      (gsize) GOODIX55X4_OUT_WIDTH * GOODIX55X4_OUT_HEIGHT;
  guint hist[256] = { 0 };
  guint lo = 0, hi = 255, cum = 0;
  const guint t_lo = (guint) (px * 5 / 100), t_hi = (guint) (px * 95 / 100);

  for (gsize p = 0; p < px; ++p)
    hist[out[p]]++;
  for (guint b = 0; b < 256; ++b)
    {
      cum += hist[b];
      if (cum >= t_lo && lo == 0)
        lo = b;
      if (cum >= t_hi)
        {
          hi = b;
          break;
        }
    }
  if (hi <= lo)
    hi = lo + 1;

  for (guint x = 0; x < GOODIX55X4_STRIPE_WIDTH; ++x)
    for (guint y = 0; y < GOODIX55X4_STRIPE_HEIGHT; ++y)
      {
        guint8 raw = out[x * GOODIX55X4_OUT_WIDTH + y];
        int v = (int) (raw - lo) * 255 / (int) (hi - lo);
        stripe->data[x + y * GOODIX55X4_STRIPE_WIDTH] =
          (guint8) CLAMP (v, 0, 255);
      }
  stripe->delta_x = 0;
  stripe->delta_y = 0;
  return stripe;
}

#ifndef GOODIX55X4_USE_TOUCH
static unsigned char
swipe_get_pixel (struct fpi_frame_asmbl_ctx *ctx,
                 struct fpi_frame           *frame,
                 unsigned int                x,
                 unsigned int                y)
{
  return frame->data[x + y * ctx->frame_width];
}
#endif /* !GOODIX55X4_USE_TOUCH */

static void
swipe_reset (FpiDeviceGoodix55x4 *self)
{
  g_slist_free_full (self->strips, g_free);
  self->strips = NULL;
#ifdef GOODIX55X4_USE_TOUCH
  g_clear_pointer (&self->touch_best_probe, goodix_touch_probe_free);
#endif /* GOODIX55X4_USE_TOUCH */
  self->strips_len = 0;
  self->swipe_frame_idx = 0;
  self->finger_seen = FALSE;
  self->finger_moving = FALSE;
  self->static_count = 0;
  self->baseline_mean = 0;
  self->have_kept = FALSE;
#ifdef GOODIX55X4_USE_TOUCH
  self->touch_have_best = FALSE;
  self->touch_best_nfeats = 0;
  self->touch_best_score = G_MININT;
  self->touch_frame_count = 0;
  g_clear_pointer (&self->touch_best_probe, goodix_touch_probe_free);
#endif /* GOODIX55X4_USE_TOUCH */
}

static void
dump_image (FpiDeviceGoodix55x4 *self, FpImage *image)
{
  static guint dump_index = 0;
  const gchar *dir = g_getenv (GOODIX55X4_DUMP_ENV);
  g_autofree gchar *path = NULL;
  const guchar *data;
  gsize data_len = 0;
  gchar header[64];
  gint header_len;

  if (!dir || !image)
    return;
  data = fp_image_get_data (image, &data_len);
  header_len = g_snprintf (header, sizeof (header), "P5\n%u %u\n255\n",
                           fp_image_get_width (image),
                           fp_image_get_height (image));
  path = g_strdup_printf ("%s/swipe_%02u.pgm", dir, dump_index++);
  {
    g_autofree gchar *buf = g_malloc (header_len + data_len);
    memcpy (buf, header, header_len);
    memcpy (buf + header_len, data, data_len);
    if (g_file_set_contents (path, buf, header_len + data_len, NULL))
      fp_dbg ("55x4 dumped swipe image to %s", path);
  }
}

#ifdef GOODIX55X4_USE_TOUCH
static void
emit_touch_best (FpiDeviceGoodix55x4 *self)
{
  g_autoptr(FpImage) image = NULL;
  g_autoptr(GBytes) packed = NULL;
  g_autoptr(GError) err = NULL;
  GoodixTouchOptions opts = goodix_touch_default_options ();
  const gsize pixels = (gsize) GOODIX55X4_STRIPE_WIDTH * GOODIX55X4_STRIPE_HEIGHT;

  if (!self->touch_best_probe)
    return;
  if (self->deactivating)
    {
      g_clear_pointer (&self->touch_best_probe, goodix_touch_probe_free);
      return;
    }
  packed = goodix_touch_probe_pack (&GOODIX_TOUCH_PROFILE_55X4, &opts,
                                    self->touch_best_probe, &err);
  g_clear_pointer (&self->touch_best_probe, goodix_touch_probe_free);
  if (!packed)
    {
      fp_warn ("55x4 goodix-touch pack failed: %s",
               err ? err->message : "unknown");
      if (!self->deactivating)
        fpi_image_device_retry_scan (FP_IMAGE_DEVICE (self),
                                     FP_DEVICE_RETRY_CENTER_FINGER);
      return;
    }

  image = fp_image_new (GOODIX55X4_STRIPE_WIDTH, GOODIX55X4_STRIPE_HEIGHT);
  memcpy (image->data, self->touch_best_stripe, pixels);
  fp_image_set_touch_probe (image, packed);
  dump_image (self, image);
  image->ppmm = GOODIX55X4_PPMM;
  image->flags |= FPI_IMAGE_PARTIAL;
  fpi_image_device_image_captured (FP_IMAGE_DEVICE (self),
                                   g_steal_pointer (&image));
}
#else
static void
submit_swipe (FpiDeviceGoodix55x4 *self)
{
  FpImage *image = NULL;
  guint frame_count = self->strips_len;

  if (frame_count >= GOODIX55X4_SWIPE_MIN_FRAMES)
    {
      struct fpi_frame_asmbl_ctx context = {
        .frame_width = GOODIX55X4_STRIPE_WIDTH,
        .frame_height = GOODIX55X4_STRIPE_HEIGHT,
        .image_width = GOODIX55X4_STRIPE_WIDTH,
        .get_pixel = swipe_get_pixel,
      };

      self->strips = g_slist_reverse (self->strips);
      goodix_tls_image_assign_stack_deltas (self->strips,
                                           GOODIX55X4_STRIPE_HEIGHT);
      image = fpi_assemble_frames (&context, self->strips);
    }

  swipe_reset (self);
  if (!image)
    {
      fp_dbg ("55x4 swipe too short (%u distinct stripes; need %u)",
              frame_count, GOODIX55X4_SWIPE_MIN_FRAMES);
      fpi_image_device_retry_scan (FP_IMAGE_DEVICE (self),
                                   FP_DEVICE_RETRY_TOO_SHORT);
      return;
    }

  fp_dbg ("55x4 assembled %u frames into %ux%u",
          frame_count, image->width, image->height);
  dump_image (self, image);
  image->ppmm = GOODIX55X4_PPMM;
  image->flags |= FPI_IMAGE_COLORS_INVERTED;
  fpi_image_device_image_captured (FP_IMAGE_DEVICE (self), image);
}
#endif /* !GOODIX55X4_USE_TOUCH */

/* One streamed frame (already decoded into self->last_frame): background
 * subtraction, >>4 crop, 4-channel FPN + p10/90, then the fork's
 * finger-presence / stripe-keep state machine. Returns TRUE when the
 * swipe ended (submit_swipe was called) or the scan should fail. */
static gboolean
process_frame (FpiDeviceGoodix55x4 *self)
{
  guint16 frame[GOODIX55X4_FRAME_SIZE];
  guint8 out[GOODIX55X4_OUT_WIDTH * GOODIX55X4_OUT_HEIGHT];
  gint mean;
  gboolean finger_present;

  memcpy (frame, self->last_frame, sizeof (frame));
  mean = (gint) goodix_tls_image_raw_mean (frame, GOODIX55X4_FRAME_SIZE);

#if GOODIX55X4_LSQ_FLAT_FIELD
  /* Opt-in LSQ flat-field (GOODIX55X4_LSQ_FLAT_FIELD, default 0 in
   * goodix55x4-profile.h): fit frame ~= a * empty_img + b, then crop
   * the 8-bit residual from the fit. The fit already stretches the
   * residual to 8 bits, so no >>4 squash is applied. Only when a
   * usable empty frame exists; otherwise fall through to the raw
   * frame. UNVALIDATED ON HARDWARE — see the profile header. */
  if (self->empty_valid &&
      goodix_tls_image_raw_mean (self->empty_img, GOODIX55X4_FRAME_SIZE) > 500)
    {
      guint8 full[GOODIX55X4_FRAME_SIZE];

      goodix_tls_image_flat_field_fit (frame, self->empty_img,
                                      GOODIX55X4_FRAME_SIZE, full);
      goodix_tls_image_crop_stripe_8bit (&GOODIX55X4_GEOMETRY, full, out);
    }
  else
    goodix_tls_image_crop_stripe_u16 (&GOODIX55X4_GEOMETRY, frame, out);
#else
  if (self->empty_valid &&
      goodix_tls_image_raw_mean (self->empty_img, GOODIX55X4_FRAME_SIZE) > 500)
    (void) goodix_tls_image_background_abs_diff (frame, self->empty_img,
                                                 GOODIX55X4_FRAME_SIZE);

  goodix_tls_image_crop_stripe_u16 (&GOODIX55X4_GEOMETRY, frame, out);
#endif
  goodix_tls_image_fpn_equalize (out, GOODIX55X4_OUT_WIDTH,
                                 GOODIX55X4_OUT_HEIGHT, 4);
  goodix_tls_image_percentile_stretch (out,
                                       (gsize) GOODIX55X4_OUT_WIDTH *
                                       GOODIX55X4_OUT_HEIGHT,
                                       10.0, 90.0);

  self->swipe_frame_idx++;
  if (self->baseline_mean == 0)
    {
      gint bm = self->empty_valid ?
                (gint) goodix_tls_image_raw_mean (self->empty_img,
                                                  GOODIX55X4_FRAME_SIZE) :
                mean;
      self->baseline_mean = bm > 500 ? bm : mean;
    }

  finger_present =
    (mean < self->baseline_mean - GOODIX55X4_FINGER_DROP);

  if (!self->finger_seen)
    {
      if (finger_present)
        {
          self->finger_seen = TRUE;
          fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self),
                                                 TRUE);
          memcpy (self->prev_out, out, sizeof (out));
          return FALSE; /* skip touch frame */
        }
      if (mean >= self->baseline_mean)
        self->baseline_mean = (self->baseline_mean * 7 + mean) / 8;
      if (self->swipe_frame_idx > GOODIX55X4_SWIPE_WAIT_FRAMES)
        {
          swipe_reset (self);
          fpi_ssm_mark_failed (self->scan_ssm,
                               fpi_device_error_new (FP_DEVICE_ERROR_GENERAL));
          return TRUE;
        }
      return FALSE;
    }

  /* Phase 2: finger down. */
#ifdef GOODIX55X4_USE_TOUCH
  if (!finger_present)
    {
      if (!self->deactivating)
        {
          if (self->touch_have_best)
            emit_touch_best (self);
          else
            fpi_image_device_retry_scan (FP_IMAGE_DEVICE (self),
                                         FP_DEVICE_RETRY_CENTER_FINGER);
        }
      swipe_reset (self);
      return TRUE;
    }
  {
    g_autofree struct fpi_frame *stripe = make_stripe (out);
    GoodixTouchOptions opts = goodix_touch_default_options ();
    g_autoptr(GoodixTouchProbe) probe = NULL;
    g_autoptr(GError) probe_err = NULL;
    guint nfeats;
    gint score;

    self->touch_frame_count++;
    probe = goodix_touch_extract_probe_u8 (&GOODIX_TOUCH_PROFILE_55X4, &opts,
                                           stripe->data, &probe_err);
    nfeats = goodix_touch_probe_feature_count (probe);
    if (probe && nfeats >= GOODIX55X4_TOUCH_MIN_FEATURES)
      {
        score = (gint) nfeats * 100 + goodix_touch_probe_quality (probe);
        if (!self->touch_have_best || score > self->touch_best_score)
          {
            self->touch_have_best = TRUE;
            memcpy (self->touch_best_stripe, stripe->data,
                    (gsize) GOODIX55X4_STRIPE_WIDTH * GOODIX55X4_STRIPE_HEIGHT);
            g_clear_pointer (&self->touch_best_probe, goodix_touch_probe_free);
            self->touch_best_probe = g_steal_pointer (&probe);
            self->touch_best_nfeats = nfeats;
            self->touch_best_score = score;
          }
      }
    if ((self->touch_have_best && self->touch_frame_count >= GOODIX55X4_TOUCH_BEST_WINDOW) ||
        self->touch_frame_count >= GOODIX55X4_TOUCH_MAX_FRAMES)
      {
        if (!self->deactivating)
          {
            if (self->touch_have_best)
              emit_touch_best (self);
            else
              fpi_image_device_retry_scan (FP_IMAGE_DEVICE (self),
                                           FP_DEVICE_RETRY_CENTER_FINGER);
          }
        swipe_reset (self);
        return TRUE;
      }
    return FALSE;
  }
#else
  if (!finger_present)
    {
      submit_swipe (self);
      return TRUE;
    }

  {
    guint diff = goodix_tls_image_mean_abs_diff (
      out, self->prev_out,
      (gsize) GOODIX55X4_OUT_WIDTH * GOODIX55X4_OUT_HEIGHT);
    memcpy (self->prev_out, out, sizeof (out));

    if (diff > GOODIX55X4_SWIPE_STATIC_THRESHOLD)
      {
        if (!self->finger_moving && self->strips)
          {
            g_slist_free_full (self->strips, g_free);
            self->strips = NULL;
            self->strips_len = 0;
          }
        self->finger_moving = TRUE;
        self->static_count = 0;
      }
    else
      {
        self->static_count++;
        if (self->finger_moving &&
            self->static_count >= GOODIX55X4_SWIPE_STATIC_FRAMES)
          {
            for (guint s = 0; s < self->static_count && self->strips; ++s)
              {
                g_free (self->strips->data);
                self->strips = g_slist_delete_link (self->strips,
                                                    self->strips);
                self->strips_len--;
              }
            submit_swipe (self);
            return TRUE;
          }
        return FALSE; /* settling or briefly static: keep streaming */
      }

    if (!self->finger_moving)
      return FALSE;

    {
      guint kdiff = self->have_kept ?
                    goodix_tls_image_mean_abs_diff (
                      out, self->last_kept_out,
                      (gsize) GOODIX55X4_OUT_WIDTH * GOODIX55X4_OUT_HEIGHT) :
                    G_MAXUINT;
      if (kdiff >= GOODIX55X4_SWIPE_KEEP_STEP)
        {
          self->strips = g_slist_prepend (self->strips, make_stripe (out));
          self->strips_len++;
          memcpy (self->last_kept_out, out, sizeof (out));
          self->have_kept = TRUE;
        }
      if (self->strips_len >= GOODIX55X4_SWIPE_MAX_FRAMES)
        {
          submit_swipe (self);
          return TRUE;
        }
    }
  }
  return FALSE;
#endif /* GOODIX55X4_USE_TOUCH */
}

enum scan_states
{
  SCAN_QUERY_MCU,
  SCAN_FDT_MODE,
  SCAN_FDT_MODE_CHECK,
  SCAN_EMPTY_CAPTURE,
  SCAN_EMPTY_STASH,
  SCAN_FDT_DOWN,
  SCAN_LED_SET,
  SCAN_GET_IMG,
  SCAN_PROCESS,
  SCAN_FDT_UP,
  SCAN_DONE,
  SCAN_NUM_STATES,
};

/* Build the dynamic fdt_down command from the fdt_mode reply baseline
 * (fork's fdt_mode_base_cb): reply = 4-byte header + N LE 16-bit zone
 * baselines, framed as {0x80, base>>1} per zone. */
static void
build_fdt_down_from_reply (FpiDeviceGoodix55x4 *self,
                           const guint8        *data,
                           gsize                len)
{
  int nzones;

  if (len <= 4)
    return;
  nzones = (int) ((len - 4) / 2);
  if (nzones > 12)
    nzones = 12;
  if (nzones <= 0)
    return;

  self->fdt_down_dyn[0] = 0x0c;
  self->fdt_down_dyn[1] = 0x01;
  for (int z = 0; z < nzones; z++)
    {
      guint16 base = data[4 + 2 * z] | (data[5 + 2 * z] << 8);
      self->fdt_down_dyn[2 + 2 * z] = 0x80;
      self->fdt_down_dyn[3 + 2 * z] = (guint8) ((base >> 1) & 0xff);
    }
  self->fdt_down_len = 2 + 2 * nzones;
  self->fdt_down_ready = TRUE;
}

static void
scan_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix55x4 *self = FPI_DEVICE_GOODIX55X4 (device);
  g_autoptr(GError) error = NULL;

  if (self->deactivating)
    {
      fpi_ssm_mark_completed (ssm);
      return;
    }

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case SCAN_QUERY_MCU:
      /* Confirm the MCU considers TLS connected (fork: cmd 0xae). */
      start_command (ssm, 0xae, zero_payload, sizeof (zero_payload), 2);
      break;

    case SCAN_FDT_MODE:
      start_command (ssm, 0x36, goodix55x4_fdt_mode,
                     sizeof (goodix55x4_fdt_mode), 2);
      break;

    case SCAN_FDT_MODE_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;

        if (!check_command_replies (self, 0x36, 2,
                                    &payload, &payload_len, &error))
          goto failure;
        /* The fdt_mode reply carries the per-zone baselines. */
        if (payload_len > 4)
          build_fdt_down_from_reply (self, payload, payload_len);
      }
      fpi_ssm_next_state (ssm);
      break;

    case SCAN_EMPTY_CAPTURE:
      {
        GoodixTlsCalCacheParams cal_params = {
          .path = GOODIX55X4_CAL_CACHE_PATH,
          .width = GOODIX55X4_WIDTH,
          .height = GOODIX55X4_HEIGHT,
        };
        g_autoptr(GError) cache_err = NULL;

        if (self->empty_valid)
          {
            fpi_ssm_jump_to_state (ssm, SCAN_FDT_DOWN);
            break;
          }
        if (goodix_tls_image_cal_cache_load (&cal_params, self->empty_img,
                                             &cache_err))
          {
            self->empty_valid = TRUE;
            fp_dbg ("55x4 loaded cached baseline from %s", cal_params.path);
            fpi_ssm_jump_to_state (ssm, SCAN_FDT_DOWN);
            break;
          }
        g_clear_error (&cache_err);
      }
      /* Empty calibration frame: fdt_up is implicit (the fork reads the
       * image straight after fdt_mode in this port's flow; the empty
       * frame is captured via the same 0x20 capture sub-SSM). */
      start_capture (ssm);
      break;

    case SCAN_EMPTY_STASH:
      {
        GoodixTlsCalCacheParams cal_params = {
          .path = GOODIX55X4_CAL_CACHE_PATH,
          .width = GOODIX55X4_WIDTH,
          .height = GOODIX55X4_HEIGHT,
        };
        g_autoptr(GError) save_err = NULL;

        memcpy (self->empty_img, self->last_frame, sizeof (self->empty_img));
        self->empty_valid = TRUE;
        if (!goodix_tls_image_cal_cache_save (&cal_params, self->empty_img,
                                              &save_err))
          fp_dbg ("55x4 could not cache baseline %s: %s",
                  cal_params.path, save_err ? save_err->message : "unknown");
      }
      fpi_ssm_next_state (ssm);
      break;

    case SCAN_FDT_DOWN:
      if (self->fdt_down_ready)
        start_command (ssm, 0x32, self->fdt_down_dyn,
                       self->fdt_down_len, 2);
      else
        start_command (ssm, 0x32, goodix55x4_fdt_down,
                       sizeof (goodix55x4_fdt_down), 2);
      break;

    case SCAN_LED_SET:
      {
        guint8 led = 0x00;
        start_command (ssm, 0xc6, &led, 1, 1);
      }
      break;

    case SCAN_GET_IMG:
      start_capture (ssm);
      break;

    case SCAN_PROCESS:
      if (process_frame (self))
        {
          /* Swipe ended or wait cap hit: wind down via FDT up only if
           * this SSM is still active and not deactivating. */
          if (self->deactivating || self->scan_ssm != ssm)
            fpi_ssm_mark_completed (ssm);
          else
            fpi_ssm_jump_to_state (ssm, SCAN_FDT_UP);
        }
      else if (self->deactivating)
        {
          fpi_ssm_mark_completed (ssm);
        }
      else
        {
          /* Keep streaming the next frame. */
          fpi_ssm_jump_to_state (ssm, SCAN_GET_IMG);
        }
      break;

    case SCAN_FDT_UP:
      start_command (ssm, 0x34, goodix55x4_fdt_up,
                     sizeof (goodix55x4_fdt_up), 2);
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
  FpiDeviceGoodix55x4 *self = FPI_DEVICE_GOODIX55X4 (device);

  self->scan_ssm = NULL;
  if (error)
    fp_err ("55x4 scan failed: %s", error->message);
  if (self->deactivating)
    {
      fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), FALSE);
      fpi_image_device_deactivate_complete (FP_IMAGE_DEVICE (self), error);
    }
  else if (error)
    fpi_image_device_session_error (FP_IMAGE_DEVICE (self), error);
}

static void
start_scan (FpiDeviceGoodix55x4 *self)
{
  if (self->scan_ssm || self->deactivating)
    return;
  self->scan_retries = 0;
  swipe_reset (self);
  self->scan_ssm = fpi_ssm_new (FP_DEVICE (self), scan_run_state,
                                SCAN_NUM_STATES);
  fpi_ssm_start (self->scan_ssm, scan_complete);
}

static void
dev_change_state (FpImageDevice *device,
                  FpiImageDeviceState state)
{
  FpiDeviceGoodix55x4 *self = FPI_DEVICE_GOODIX55X4 (device);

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

/* id_table lives in goodix55x4-profile.{h,c} (goodix55x4_id_table)
 * so the unit test can assert the claim set, incl. 27c6:5584. */

static void
fpi_device_goodix55x4_init (FpiDeviceGoodix55x4 *self)
{
  self->rx_buffer = g_byte_array_new ();
  self->config = g_byte_array_new ();
  g_byte_array_append (self->config, goodix55x4_config,
                       sizeof (goodix55x4_config));
  self->state = FPI_IMAGE_DEVICE_STATE_INACTIVE;
}

static void
fpi_device_goodix55x4_finalize (GObject *object)
{
  FpiDeviceGoodix55x4 *self = FPI_DEVICE_GOODIX55X4 (object);

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  g_clear_object (&self->io_cancellable);
  g_clear_pointer (&self->rx_buffer, g_byte_array_unref);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  g_clear_pointer (&self->config, g_byte_array_unref);
  g_slist_free_full (self->strips, g_free);
  self->strips = NULL;
#ifdef GOODIX55X4_USE_TOUCH
  g_clear_pointer (&self->touch_best_probe, goodix_touch_probe_free);
#endif /* GOODIX55X4_USE_TOUCH */

  G_OBJECT_CLASS (fpi_device_goodix55x4_parent_class)->finalize (object);
}

static void
fpi_device_goodix55x4_class_init (FpiDeviceGoodix55x4Class *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  FpDeviceClass *device_class = FP_DEVICE_CLASS (klass);
  FpImageDeviceClass *image_class = FP_IMAGE_DEVICE_CLASS (klass);

  object_class->finalize = fpi_device_goodix55x4_finalize;

  device_class->id = FP_COMPONENT;
  device_class->full_name = "Goodix 27c6:55b4 / 27c6:55a4";
  device_class->type = FP_DEVICE_TYPE_USB;
  device_class->id_table = goodix55x4_id_table;
#ifdef GOODIX55X4_USE_TOUCH
  device_class->nr_enroll_stages = GOODIX_TOUCH_PROFILE_55X4.enroll_max_frames;
  device_class->scan_type = FP_SCAN_TYPE_PRESS;
#else
  device_class->nr_enroll_stages = 6;
  device_class->scan_type = FP_SCAN_TYPE_SWIPE;
#endif /* GOODIX55X4_USE_TOUCH */
  /* Fork value: the sensor is streamed continuously, so the modelled
   * thermal load must not spuriously disable multi-stage enroll. */
  device_class->temp_hot_seconds = 30 * 60;
  device_class->temp_cold_seconds = 9 * 60;

  /* Live separation on the fork's hardware: genuine bozorth ~30-62,
   * impostor <=14. 24 sits in the gap. UNVALIDATED on 55b4/55a4. */
  image_class->bz3_threshold = 24;
  image_class->img_width = GOODIX55X4_STRIPE_WIDTH; /* 168 */
#ifdef GOODIX55X4_USE_TOUCH
  image_class->img_height = GOODIX55X4_STRIPE_HEIGHT; /* 48 */
  image_class->algorithm = FPI_PRINT_GOODIX_TOUCH;
#else
  image_class->img_height = 0; /* variable */
#endif /* GOODIX55X4_USE_TOUCH */

  image_class->img_open = dev_open;
  image_class->img_close = dev_close;
  image_class->activate = dev_activate;
  image_class->change_state = dev_change_state;
  image_class->deactivate = dev_deactivate;
  device_class->cancel = dev_cancel;

  fpi_device_class_auto_initialize_features (device_class);
}
