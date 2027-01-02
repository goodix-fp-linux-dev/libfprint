/*
 * Goodix 27c6:5125 (APP12509) driver.
 *
 * Port of sorguido/goodix-27c6-5125 (libfprint-driver/, main) onto the
 * shared goodix-tls-* cores. Upstream is an FpImageDevice with a
 * host-side pairing model: the TLS PSK is generated at pairing and
 * stored host-side (goodix_pairing_provision / goodix_self_state);
 * the device only ever holds its hash in the 0xbb020003 TLV, and the
 * bb010002 DPAPI blob is an opaque Windows envelope that is
 * validated, never decrypted. This port has no pairing backend, so
 * the PSK comes from a two-line hex key file (GOODIX5125_PSK_FILE,
 * goodix-tls-psk) and a missing/unreadable file fails open. The
 * CONFIG90 upload is OTP-derived (goodix_config90 type-12), the
 * decoder is the canonical 80x64 transposed raster, and matching is
 * ChicagoHS (12 enroll stages) upstream; the Chicago engine has no
 * core equivalent, so this port falls back to SIGFM under
 * -Dsigfm=enabled / NBIS otherwise (21 enroll stages), keeping the
 * FpImageDevice class and press scan type.
 *
 * UNVALIDATED ON HARDWARE: no 5125 device or capture exists in
 * this tree. Opt-in only.
 *
 * Copyright (C) 2026 Elvin Starry (port)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <config.h>
#define FP_COMPONENT "goodix5125"

#include "drivers_api.h"
#include "goodix5125.h"
#include "goodix5125-profile.h"
#include "goodix-tls-image.h"
#include "goodix-tls-proto.h"
#include "goodix-tls-psk.h"
#include "goodix-tls-session.h"

#include "fpi-assembling.h"
#include "fpi-byte-utils.h"
#include "fpi-device.h"
#include "fpi-image.h"
#include "fpi-log.h"
#include "fp-image-device-private.h"

#ifdef HAVE_GOODIX_CHICAGO
#include "goodix-chicago/goodix-chicago.h"
#endif /* HAVE_GOODIX_CHICAGO */
#ifdef GOODIX5125_USE_TOUCH
#include "goodix-touch/goodix-touch-driver.h"
#endif /* GOODIX5125_USE_TOUCH */

#include <string.h>

#define GOODIX5125_MAX_TRANSFER 32768
#define GOODIX5125_USB_TIMEOUT 3000

#define GOODIX5125_PSK_FILE_ENV "GOODIX5125_PSK_FILE"
#define GOODIX5125_PSK_FILE_DEFAULT "/var/lib/fprint/goodix5125-psk/psk.hex"

/* No built-in PSK (upstream pairing generates and stores it
 * host-side); dev_open requires GOODIX5125_PSK_FILE. */

typedef struct
{
  GByteArray *packet;
  gsize       write_offset;
  guint       reply_count;
  guint       replies_received;
} Goodix5125Exchange;

#ifdef HAVE_GOODIX_CHICAGO
#define GOODIX5125_CAL_CACHE_PATH "/var/lib/fprint/goodix5125-calibration.bin"
#endif /* HAVE_GOODIX_CHICAGO */

struct _FpiDeviceGoodix5125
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
  guint8 tls_psk[GOODIX5125_PSK_LEN];

#ifdef HAVE_GOODIX_CHICAGO
  /* ChicagoHS preprocessing state, seeded from a cached or open-time
   * no-finger ImageBase (never from a finger-on capture). UNVALIDATED. */
  GoodixChicagoPreprocessor *chicago_preprocessor;
  guint16 chicago_base[GOODIX5125_FRAME_SIZE];
#endif /* HAVE_GOODIX_CHICAGO */


  guint16 last_frame[GOODIX5125_FRAME_SIZE];
};

G_DECLARE_FINAL_TYPE (FpiDeviceGoodix5125, fpi_device_goodix5125, FPI,
                      DEVICE_GOODIX5125, FpImageDevice)
G_DEFINE_TYPE (FpiDeviceGoodix5125, fpi_device_goodix5125,
               FP_TYPE_IMAGE_DEVICE)


static const guint8 zero_payload[] = { 0x00, 0x00 };
static const guint8 firmware_payload[] = { 0x00, 0x00 };
static const guint8 capture_payload[] = { 0x01, 0x00 };
static const guint8 nop_payload[] = { 0x00, 0x00, 0x00, 0x00 };


static void exchange_free (Goodix5125Exchange *exchange)
{
  g_clear_pointer (&exchange->packet, g_byte_array_unref);
  g_free (exchange);
}

static GCancellable *
transfer_cancellable (FpiDeviceGoodix5125 *self)
{
  return self->io_cancellable;
}

static void exchange_read_more (FpiSsm *ssm);

static gboolean
exchange_consume_reply (FpiSsm *ssm)
{
  FpiDeviceGoodix5125 *self = FPI_DEVICE_GOODIX5125 (fpi_ssm_get_device (ssm));
  Goodix5125Exchange *exchange = fpi_ssm_get_data (ssm);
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
  if (packet_len > GOODIX5125_MAX_TRANSFER)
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
          fp_warn ("5125: discarding %u unexpected bytes after reply",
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
  FpiDeviceGoodix5125 *self = FPI_DEVICE_GOODIX5125 (device);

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
  FpiDeviceGoodix5125 *self = FPI_DEVICE_GOODIX5125 (fpi_ssm_get_device (ssm));
  FpiUsbTransfer *transfer;

  if (exchange_consume_reply (ssm))
    return;

  transfer = fpi_usb_transfer_new (FP_DEVICE (self));
  fpi_usb_transfer_fill_bulk (transfer, self->bulk_in,
                              GOODIX5125_MAX_TRANSFER);
  transfer->ssm = ssm;
  transfer->short_is_error = FALSE;
  fpi_usb_transfer_submit (transfer, GOODIX5125_USB_TIMEOUT,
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
  Goodix5125Exchange *exchange = fpi_ssm_get_data (ssm);

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case EXCHANGE_WRITE:
      {
        FpiUsbTransfer *transfer = fpi_usb_transfer_new (device);
        gsize length = MIN ((gsize) 64, exchange->packet->len);

        fpi_usb_transfer_fill_bulk_full (
          transfer, FPI_DEVICE_GOODIX5125 (device)->bulk_out,
          g_memdup2 (exchange->packet->data, length), length, g_free);
        transfer->ssm = ssm;
        transfer->short_is_error = TRUE;
        fpi_usb_transfer_submit (transfer, GOODIX5125_USB_TIMEOUT,
                                 transfer_cancellable (
                                   FPI_DEVICE_GOODIX5125 (device)),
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
  FpiDeviceGoodix5125 *self =
    FPI_DEVICE_GOODIX5125 (fpi_ssm_get_device (parent));
  Goodix5125Exchange *exchange = g_new0 (Goodix5125Exchange, 1);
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
check_command_replies (FpiDeviceGoodix5125 *self,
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
  OPEN_TLS_PREPARE,
  OPEN_TLS_CONNECT_SEND,
  OPEN_TLS_CONNECT_PROCESS,
  OPEN_TLS_FINISH_PROCESS,
  OPEN_TLS_SETTLE,
#ifdef HAVE_GOODIX_CHICAGO
  OPEN_CHICAGO_BASE_CAPTURE,
  OPEN_CHICAGO_BASE_BUILD,
#endif /* HAVE_GOODIX_CHICAGO */
  OPEN_NUM_STATES,
};

static gboolean
check_firmware (FpiDeviceGoodix5125 *self,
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
                           "5125 firmware response is empty");
      return FALSE;
    }

  firmware = g_strndup ((const char *) payload, payload_len);
  if (strcmp (firmware, GOODIX5125_FIRMWARE_VERSION) != 0)
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                   "Invalid 5125 firmware: \"%s\"", firmware);
      return FALSE;
    }
  fp_dbg ("5125 firmware: %s", firmware);
  return TRUE;
}

static gboolean
check_psk_read (FpiDeviceGoodix5125 *self,
                GError             **error)
{
  const guint8 *payload;
  gsize payload_len;
  guint32 flags;
  guint32 length;

  if (!check_command_replies (self, 0xe4, 2,
                              &payload, &payload_len, error))
    return FALSE;
  /* Reply: status byte, TLV flags + length (LE), then the stored
   * PSK hash. Upstream this is the bb020003 validator: the hash is
   * host-side pairing state, not a built-in constant, so only the
   * shape is checked; the TLS handshake is the real gate. */
  if (payload_len < 1 + 8 || payload[0] != 0x00)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "5125 preset PSK read failed");
      return FALSE;
    }
  flags = FP_READ_UINT32_LE (payload + 1);
  length = FP_READ_UINT32_LE (payload + 5);
  if (flags != GOODIX5125_PSK_FLAGS)
    fp_warn ("5125: unexpected device PSK flags: 0x%08x (expected 0x%08x)",
             flags, GOODIX5125_PSK_FLAGS);
  if (length != GOODIX5125_PSK_LEN || payload_len != 1 + 8 + length)
    fp_warn ("5125: unexpected device PSK reply length: %u", length);
  return TRUE;
}

#ifdef HAVE_GOODIX_CHICAGO
static void start_capture (FpiSsm *parent);
#endif /* HAVE_GOODIX_CHICAGO */

static void
open_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix5125 *self = FPI_DEVICE_GOODIX5125 (device);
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
        /* Preset-PSK read (survey: GOODIX_5125_PSK_FLAGS, length 0). */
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
        /* Upstream preflight reset: { 0x01, 0x14 }; no reset-number
         * reply is checked on the 5125. */
        guint8 reset_payload[] = { 0x01, 0x14 };
        start_command (ssm, 0xa2, reset_payload, sizeof (reset_payload), 2);
      }
      break;

    case OPEN_RESET_CHECK:
      if (!check_command_replies (self, 0xa2, 2, NULL, NULL, &error))
        goto failure;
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
        if (payload_len < GOODIX5125_OTP_LENGTH)
          {
            g_set_error (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                         "5125 OTP is invalid (len: %" G_GSIZE_FORMAT ")",
                         payload_len);
            goto failure;
          }
        /* Upstream reads the chip id via 0x82 first; the derivation
         * only distinguishes 0x2503/0x2504, so try both (the first
         * one that passes OTP CRCs wins). */
        {
          guint8 derived[GOODIX5125_CONFIG90_LENGTH];
          gboolean ok = goodix5125_derive_config90 (GOODIX5125_CHIP_ID_2503,
                                                    payload,
                                                    GOODIX5125_OTP_LENGTH,
                                                    derived);
          if (!ok)
            ok = goodix5125_derive_config90 (GOODIX5125_CHIP_ID_2504,
                                             payload,
                                             GOODIX5125_OTP_LENGTH,
                                             derived);
          if (!ok)
            {
              g_set_error_literal (&error, FP_DEVICE_ERROR,
                                   FP_DEVICE_ERROR_PROTO,
                                   "5125 OTP CONFIG90 derivation failed");
              goto failure;
            }
          g_byte_array_set_size (self->config, 0);
          g_byte_array_append (self->config, derived, sizeof (derived));
        }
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
                                 "5125 config upload failed");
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
                                 "Invalid 5125 TLS connect reply count");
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
                                   "5125 TLS produced no server flight");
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
                                 "Invalid 5125 TLS handshake reply count");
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
                                 "5125 TLS handshake did not complete");
            goto failure;
          }

        server_flight = goodix_tls_session_drain (self->tls_session,
                                                  &error);
        if (!server_flight || server_flight->len == 0)
          {
            if (!error)
              g_set_error_literal (&error, FP_DEVICE_ERROR,
                                   FP_DEVICE_ERROR_PROTO,
                                   "5125 TLS produced no final flight");
            goto failure;
          }
        packet = goodix_tls_build_tls (server_flight->data,
                                       server_flight->len);
        start_exchange (ssm, packet, 0);
        break;
      }

    case OPEN_TLS_SETTLE:
#ifdef HAVE_GOODIX_CHICAGO
      {
        GoodixTlsCalCacheParams cal_params = {
          .path = GOODIX5125_CAL_CACHE_PATH,
          .width = GOODIX5125_WIDTH,
          .height = GOODIX5125_HEIGHT,
        };
        g_autoptr(GError) cache_err = NULL;

        if (!self->chicago_preprocessor &&
            goodix_tls_image_cal_cache_load (&cal_params, self->chicago_base,
                                             &cache_err))
          {
            self->chicago_preprocessor =
              goodix_chicago_new_preprocessor (self->chicago_base, &error);
            if (!self->chicago_preprocessor)
              goto failure;
            fp_dbg ("5125 loaded cached Chicago ImageBase from %s",
                    cal_params.path);
            fpi_ssm_mark_completed (ssm);
            break;
          }
        if (self->chicago_preprocessor)
          {
            fpi_ssm_mark_completed (ssm);
            break;
          }
        g_clear_error (&cache_err);
      }
#endif /* HAVE_GOODIX_CHICAGO */
      fpi_ssm_next_state_delayed (ssm, 10);
      break;

#ifdef HAVE_GOODIX_CHICAGO
    case OPEN_CHICAGO_BASE_CAPTURE:
      /* Capture a dedicated no-finger ImageBase right after TLS settle,
       * before scan activation can present a finger-on frame. */
      start_capture (ssm);
      break;

    case OPEN_CHICAGO_BASE_BUILD:
      {
        GoodixTlsCalCacheParams cal_params = {
          .path = GOODIX5125_CAL_CACHE_PATH,
          .width = GOODIX5125_WIDTH,
          .height = GOODIX5125_HEIGHT,
        };
        g_autoptr(GError) save_err = NULL;

        memcpy (self->chicago_base, self->last_frame,
                sizeof (self->chicago_base));
        g_clear_pointer (&self->chicago_preprocessor,
                         goodix_chicago_preprocessor_free);
        self->chicago_preprocessor =
          goodix_chicago_new_preprocessor (self->chicago_base, &error);
        if (!self->chicago_preprocessor)
          goto failure;
        if (!goodix_tls_image_cal_cache_save (&cal_params, self->chicago_base,
                                              &save_err))
          fp_dbg ("5125 could not cache Chicago ImageBase %s: %s",
                  cal_params.path, save_err ? save_err->message : "unknown");
        else
          fp_dbg ("5125 saved Chicago ImageBase cache to %s", cal_params.path);
        fpi_ssm_mark_completed (ssm);
      }
      break;
#endif /* HAVE_GOODIX_CHICAGO */

    default:
      g_assert_not_reached ();
    }

  return;

failure:
  fpi_ssm_mark_failed (ssm, g_steal_pointer (&error));
}

static void release_interface (FpiDeviceGoodix5125 *self, GError **error);

static void
open_complete (FpiSsm *ssm, FpDevice *device, GError *error)
{
  FpiDeviceGoodix5125 *self = FPI_DEVICE_GOODIX5125 (device);

  if (error)
    release_interface (self, NULL);

  fpi_image_device_open_complete (FP_IMAGE_DEVICE (self), error);
}

static gboolean
claim_and_validate_interface (FpiDeviceGoodix5125 *self,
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
                           "5125 USB interface or bulk endpoints are missing");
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

static void release_interface (FpiDeviceGoodix5125 *self, GError **error)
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
  FpiDeviceGoodix5125 *self = FPI_DEVICE_GOODIX5125 (device);
  g_autoptr(GError) error = NULL;
  const char *psk_file;

  psk_file = g_getenv (GOODIX5125_PSK_FILE_ENV);
  if (psk_file == NULL || *psk_file == '\0')
    psk_file = GOODIX5125_PSK_FILE_DEFAULT;
  {
    guint8 hash[GOODIX5125_PSK_LEN];
    if (!goodix_tls_psk_load_file (psk_file, self->tls_psk, hash, &error))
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

  fpi_ssm_start (fpi_ssm_new (FP_DEVICE (self), open_run_state,
                              OPEN_NUM_STATES),
                open_complete);
}

static void
dev_close (FpImageDevice *device)
{
  FpiDeviceGoodix5125 *self = FPI_DEVICE_GOODIX5125 (device);

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
#ifdef HAVE_GOODIX_CHICAGO
  g_clear_pointer (&self->chicago_preprocessor,
                   goodix_chicago_preprocessor_free);
#endif /* HAVE_GOODIX_CHICAGO */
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
  FpiDeviceGoodix5125 *self = FPI_DEVICE_GOODIX5125 (device);

  /* Press-and-hold after activation; TLS was opened in open. */
  self->deactivating = FALSE;
  g_clear_object (&self->io_cancellable);
  self->io_cancellable = g_cancellable_new ();
  fpi_image_device_activate_complete (device, NULL);
}

static void
dev_deactivate (FpImageDevice *device)
{
  FpiDeviceGoodix5125 *self = FPI_DEVICE_GOODIX5125 (device);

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

/* ---- capture: one 0x20 image request, decrypted via the session ---- */

static void
capture_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix5125 *self = FPI_DEVICE_GOODIX5125 (device);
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
          GOODIX5125_PLAINTEXT_LENGTH);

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

        while (plaintext->len < GOODIX5125_PLAINTEXT_LENGTH)
          {
            guint8 buffer[GOODIX5125_PLAINTEXT_LENGTH];
            gssize length = goodix_tls_session_read (
              self->tls_session, buffer,
              GOODIX5125_PLAINTEXT_LENGTH - plaintext->len, &error);

            if (length > 0)
              {
                g_byte_array_append (plaintext, buffer, length);
                continue;
              }
            if (length == 0)
              {
                g_set_error_literal (&error, FP_DEVICE_ERROR,
                                     FP_DEVICE_ERROR_PROTO,
                                     "Incomplete 5125 TLS image record");
                goto capture_failure;
              }
            goto capture_failure;
          }

        if (!goodix_tls_image_unpack_frame (&GOODIX5125_GEOMETRY,
                                            plaintext->data,
                                            GOODIX5125_HEADER_BYTES + GOODIX5125_PACKED_LENGTH,
                                            self->last_frame, &error))
          goto capture_failure;

        fpi_ssm_mark_completed (ssm);
        break;
      }

    invalid_capture:
      g_set_error_literal (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Invalid 5125 capture reply count");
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

/* ---- image pipeline: ported from goodix5xx.c / goodix5125.c ---- */

#ifdef HAVE_GOODIX_CHICAGO
/* Extract a ChicagoHS probe from the raw 12-bit frame using the no-finger
 * ImageBase preprocessor initialized during dev_open(). Never seed the
 * preprocessor from self->last_frame (which holds a finger-on capture). */
static gboolean
chicago_extract_probe (FpiDeviceGoodix5125 *self,
                       FpImage             *img,
                       GError              **error)
{
  g_autoptr(GError) local_error = NULL;
  GoodixChicagoProbe *probe = NULL;

  if (!self->chicago_preprocessor)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_GENERAL,
                           "5125 Chicago preprocessor not initialized from no-finger ImageBase");
      return FALSE;
    }
  probe = goodix_chicago_prepare_probe (self->chicago_preprocessor,
                                        self->last_frame, &local_error);
  if (!probe)
    {
      g_propagate_error (error, g_steal_pointer (&local_error));
      return FALSE;
    }
  fp_image_set_chicago_probe (img, probe);
  return TRUE;
}
#endif /* HAVE_GOODIX_CHICAGO */

static FpImage *
process_frame (FpiDeviceGoodix5125 *self)
{
  FpImage *img = fp_image_new (GOODIX5125_WIDTH, GOODIX5125_HEIGHT);
  goodix_tls_image_normalize_u16 (self->last_frame, GOODIX5125_WIDTH,
                                  GOODIX5125_HEIGHT, 0, img->data);
  img->flags |= FPI_IMAGE_COLORS_INVERTED;
#ifdef GOODIX5125_USE_TOUCH
  {
    g_autoptr(GError) touch_err = NULL;
    guint nfeats = 0;

    if (!goodix_touch_attach_probe_u8 (img, &GOODIX_TOUCH_PROFILE_5125,
                                       img->data, &nfeats, &touch_err))
      {
        fp_dbg ("5125 goodix-touch retry (feats=%u%s%s)",
                nfeats, touch_err ? ": " : "",
                touch_err ? touch_err->message : "");
        g_object_unref (img);
        return NULL;
      }
  }
#elif defined(HAVE_GOODIX_CHICAGO)
  {
    GError *error = NULL;
    if (!chicago_extract_probe (self, img, &error))
      {
        g_warning ("5125 Chicago extraction failed: %s", error->message);
        g_error_free (error);
        g_object_unref (img);
        return NULL;
      }
  }
#endif /* HAVE_GOODIX_CHICAGO */
  return img;
}

enum scan_states
{
  SCAN_GET_IMG,
  SCAN_DONE,
  SCAN_NUM_STATES,
};

static void
scan_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix5125 *self = FPI_DEVICE_GOODIX5125 (device);

  if (self->deactivating)
    {
      fpi_ssm_mark_completed (ssm);
      return;
    }

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case SCAN_GET_IMG:
      fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), TRUE);
      start_capture (ssm);
      break;

    case SCAN_DONE:
      {
        FpImage *img = process_frame (self);
        fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), FALSE);
        if (img)
          fpi_image_device_image_captured (FP_IMAGE_DEVICE (self), img);
        else
          fpi_image_device_retry_scan (FP_IMAGE_DEVICE (self),
                                       FP_DEVICE_RETRY_GENERAL);
        fpi_ssm_mark_completed (ssm);
      }
      break;

    default:
      g_assert_not_reached ();
    }
}

static void
scan_complete (FpiSsm *ssm, FpDevice *device, GError *error)
{
  FpiDeviceGoodix5125 *self = FPI_DEVICE_GOODIX5125 (device);

  self->scan_ssm = NULL;
  if (error)
    fp_err ("5125 scan failed: %s", error->message);
  if (self->deactivating)
    {
      fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), FALSE);
      fpi_image_device_deactivate_complete (FP_IMAGE_DEVICE (self), error);
    }
  else if (error)
    fpi_image_device_session_error (FP_IMAGE_DEVICE (self), error);
}

static void
start_scan (FpiDeviceGoodix5125 *self)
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
  FpiDeviceGoodix5125 *self = FPI_DEVICE_GOODIX5125 (device);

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
  { .vid = 0x27c6, .pid = 0x5125 },
  { .vid = 0, .pid = 0, .driver_data = 0 },
};

static void
fpi_device_goodix5125_init (FpiDeviceGoodix5125 *self)
{
  self->rx_buffer = g_byte_array_new ();
  self->config = g_byte_array_new ();
  self->state = FPI_IMAGE_DEVICE_STATE_INACTIVE;
}

static void
fpi_device_goodix5125_finalize (GObject *object)
{
  FpiDeviceGoodix5125 *self = FPI_DEVICE_GOODIX5125 (object);

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  g_clear_object (&self->io_cancellable);
  g_clear_pointer (&self->rx_buffer, g_byte_array_unref);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  g_clear_pointer (&self->config, g_byte_array_unref);

  G_OBJECT_CLASS (fpi_device_goodix5125_parent_class)->finalize (object);
}

static void
fpi_device_goodix5125_class_init (FpiDeviceGoodix5125Class *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  FpDeviceClass *device_class = FP_DEVICE_CLASS (klass);
  FpImageDeviceClass *image_class = FP_IMAGE_DEVICE_CLASS (klass);

  object_class->finalize = fpi_device_goodix5125_finalize;

  device_class->id = FP_COMPONENT;
  device_class->full_name = "Goodix 27c6:5125";
  device_class->type = FP_DEVICE_TYPE_USB;
  device_class->id_table = id_table;
#ifdef GOODIX5125_USE_TOUCH
  device_class->nr_enroll_stages = GOODIX_TOUCH_PROFILE_5125.enroll_max_frames;
#elif defined(HAVE_GOODIX_CHICAGO)
  device_class->nr_enroll_stages = GOODIX5125_ENROLL_STAGES_CHICAGO;
#else
  device_class->nr_enroll_stages = GOODIX5125_ENROLL_STAGES;
#endif /* GOODIX5125_USE_TOUCH / HAVE_GOODIX_CHICAGO */
  device_class->scan_type = FP_SCAN_TYPE_PRESS;

  image_class->bz3_threshold = 24;
#ifdef GOODIX5125_USE_TOUCH
  image_class->algorithm = FPI_PRINT_GOODIX_TOUCH;
#elif defined(HAVE_SIGFM)
  image_class->algorithm = FPI_PRINT_SIGFM;
#elif defined(HAVE_GOODIX_CHICAGO)
  image_class->algorithm = FPI_PRINT_CHICAGO;
#endif /* GOODIX5125_USE_TOUCH / HAVE_GOODIX_CHICAGO */
  image_class->img_width = GOODIX5125_WIDTH;
  image_class->img_height = GOODIX5125_HEIGHT;

  image_class->img_open = dev_open;
  image_class->img_close = dev_close;
  image_class->activate = dev_activate;
  image_class->change_state = dev_change_state;
  image_class->deactivate = dev_deactivate;
  device_class->cancel = dev_cancel;

  fpi_device_class_auto_initialize_features (device_class);
}
