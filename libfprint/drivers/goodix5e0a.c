/*
 * Goodix 27c6:5e0a (GM168SEC) driver.
 *
 * Port of the community goodixtls5e0a driver (PR #42, jitendradara12)
 * onto the shared goodix-tls-* cores, following the goodix55x4
 * template: the socketpair/pthread base class (FpiDeviceGoodixTls5xx)
 * is replaced by the 55a2-style SSM + memory-BIO session pump, and
 * the 64x80 blocked frame is unpacked via GOODIX5E0A_GEOMETRY
 * (goodix-tls-image). The activation ladder (NOP, chip enable,
 * firmware, preset-PSK read, TLS, config upload, enable chip) and
 * the scan flow (0xae query, 0xd6 session, FDT down, 0x20 capture,
 * FDT up) and the 2x-bilinear upscale pipeline follow PR #42.
 *
 * UNVALIDATED ON HARDWARE: no 5e0a device or capture exists in this
 * tree. Constants are carried over from PR #42 unmodified. Opt-in
 * only (-Ddrivers=...,goodix5e0a), not in default_drivers.
 *
 * Copyright (C) 2026 The libfprint Goodix 5e0a contributors
 * Copyright (C) 2026 Elvin Starry (port)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <config.h>
#define FP_COMPONENT "goodix5e0a"

#include "drivers_api.h"
#include "goodix5e0a.h"
#include "goodix5e0a-profile.h"
#include "goodix-tls-bestofn.h"
#include "goodix-tls-image.h"
#include "goodix-tls-proto.h"
#include "goodix-tls-psk.h"
#include "goodix-tls-session.h"
#ifdef GOODIX5E0A_USE_TOUCH
#include "goodix-touch/goodix-touch-driver.h"
#endif /* GOODIX5E0A_USE_TOUCH */

#include "fpi-assembling.h"
#include "fpi-byte-utils.h"
#include "fpi-device.h"
#include "fpi-log.h"
#include "fp-image-device-private.h"

#include <string.h>
#include <math.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wredundant-decls"
#include "nbis/include/lfs.h"
#pragma GCC diagnostic pop

#define GOODIX5E0A_MAX_TRANSFER 32768
#define GOODIX5E0A_USB_TIMEOUT 3000
#define GOODIX5E0A_PPMM (500.0 / 25.4)

/* 5e0a CMD 0xd6 session start (PR #42). */
#define GOODIX5E0A_CMD_SESSION_D6 0xd6

typedef struct
{
  GByteArray *packet;
  gsize       write_offset;
  guint       reply_count;
  guint       replies_received;
  guint       timeout_ms;
} Goodix5e0aExchange;

struct _FpiDeviceGoodix5e0a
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
  guint8 tls_psk[GOODIX5E0A_PSK_LEN];

  guint16 last_frame[GOODIX5E0A_FRAME_SIZE];

  gboolean session_started;
  /* Best-of-N burst selector (verify/identify only). */
  GoodixTlsBestOfN bestofn;
  gboolean retry_guard;
  gint64 retry_guard_mono;
};

G_DECLARE_FINAL_TYPE (FpiDeviceGoodix5e0a, fpi_device_goodix5e0a, FPI,
                      DEVICE_GOODIX5E0A, FpImageDevice)
G_DEFINE_TYPE (FpiDeviceGoodix5e0a, fpi_device_goodix5e0a,
               FP_TYPE_IMAGE_DEVICE)

static void reset_touch_frames (FpiDeviceGoodix5e0a *self);
static guint goodix5e0a_score_minutiae (FpImage *img, gpointer user_data);
static void deliver_frame (FpiDeviceGoodix5e0a *self, FpiSsm *ssm);
static gboolean goodix5e0a_unpack_wire_frame (const guint8 *wire, gsize wire_len,
                                              guint16 *frame, GError **error);

static const guint8 zero_payload[] = { 0x00, 0x00 };
static const guint8 firmware_payload[] = { 0x00, 0x00 };
static const guint8 nop_payload[] = { 0x00, 0x00, 0x00, 0x00 };

static void exchange_free (Goodix5e0aExchange *exchange)
{
  g_clear_pointer (&exchange->packet, g_byte_array_unref);
  g_free (exchange);
}

static GCancellable *
transfer_cancellable (FpiDeviceGoodix5e0a *self)
{
  return self->io_cancellable;
}

static void exchange_read_more (FpiSsm *ssm);

static gboolean
exchange_consume_reply (FpiSsm *ssm)
{
  FpiDeviceGoodix5e0a *self = FPI_DEVICE_GOODIX5E0A (fpi_ssm_get_device (ssm));
  Goodix5e0aExchange *exchange = fpi_ssm_get_data (ssm);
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
  if (packet_len > GOODIX5E0A_MAX_TRANSFER)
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
          fp_warn ("5e0a: discarding %" G_GSIZE_FORMAT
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
  FpiDeviceGoodix5e0a *self = FPI_DEVICE_GOODIX5E0A (device);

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
  FpiDeviceGoodix5e0a *self = FPI_DEVICE_GOODIX5E0A (fpi_ssm_get_device (ssm));
  Goodix5e0aExchange *exchange = fpi_ssm_get_data (ssm);
  FpiUsbTransfer *transfer;

  if (exchange_consume_reply (ssm))
    return;

  transfer = fpi_usb_transfer_new (FP_DEVICE (self));
  fpi_usb_transfer_fill_bulk (transfer, self->bulk_in,
                              GOODIX5E0A_MAX_TRANSFER);
  transfer->ssm = ssm;
  transfer->short_is_error = FALSE;
  fpi_usb_transfer_submit (transfer, exchange->timeout_ms ? exchange->timeout_ms : GOODIX5E0A_USB_TIMEOUT,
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
  Goodix5e0aExchange *exchange = fpi_ssm_get_data (ssm);

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case EXCHANGE_WRITE:
      {
        FpiUsbTransfer *transfer = fpi_usb_transfer_new (device);
        gsize length = MIN ((gsize) 64, exchange->packet->len);

        fpi_usb_transfer_fill_bulk_full (
          transfer, FPI_DEVICE_GOODIX5E0A (device)->bulk_out,
          g_memdup2 (exchange->packet->data, length), length, g_free);
        transfer->ssm = ssm;
        transfer->short_is_error = TRUE;
        fpi_usb_transfer_submit (transfer, GOODIX5E0A_USB_TIMEOUT,
                                 transfer_cancellable (
                                   FPI_DEVICE_GOODIX5E0A (device)),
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
start_exchange_timeout (FpiSsm    *parent,
                        GByteArray *packet,
                        guint       reply_count,
                        guint       timeout_ms)
{
  FpiDeviceGoodix5e0a *self =
    FPI_DEVICE_GOODIX5E0A (fpi_ssm_get_device (parent));
  Goodix5e0aExchange *exchange = g_new0 (Goodix5e0aExchange, 1);
  FpiSsm *child;

  exchange->packet = g_byte_array_ref (packet);
  exchange->reply_count = reply_count;
  exchange->timeout_ms = timeout_ms;
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  self->last_replies = g_ptr_array_new_with_free_func (
    (GDestroyNotify) g_byte_array_unref);

  child = fpi_ssm_new (FP_DEVICE (self), exchange_run_state,
                       EXCHANGE_NUM_STATES);
  fpi_ssm_set_data (child, exchange, (GDestroyNotify) exchange_free);
  fpi_ssm_start_subsm (parent, child);
}

static void
start_exchange (FpiSsm    *parent,
                GByteArray *packet,
                guint       reply_count)
{
  start_exchange_timeout (parent, packet, reply_count,
                          GOODIX5E0A_USB_TIMEOUT);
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

/* Like start_command, but with a custom USB timeout for the
 * exchange's read transfers (long waits for FDT DOWN / finger lift). */
static void
start_command_timeout (FpiSsm       *parent,
                       guint8         command,
                       const guint8  *payload,
                       gsize          payload_len,
                       guint          reply_count,
                       guint          timeout_ms)
{
  g_autoptr(GByteArray) packet =
    goodix_tls_build_command (command, payload, payload_len);
  start_exchange_timeout (parent, packet, reply_count, timeout_ms);
}

static gboolean
check_command_replies (FpiDeviceGoodix5e0a *self,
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
check_firmware (FpiDeviceGoodix5e0a *self,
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
                           "5e0a firmware response is empty");
      return FALSE;
    }

  /* PR #42 accepts the exact firmware string; tolerate the 10034
   * (PR #34) and 10036 (PR #42) GM168SEC builds. */
  firmware = g_strndup ((const char *) payload, payload_len);
  if (!g_str_has_prefix (firmware, "GFUSB_GM168SEC_APP_1003")
      || !(g_str_has_suffix (firmware, "4") || g_str_has_suffix (firmware, "6")))
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                  "Invalid 5e0a firmware: \"%s\"", firmware);
      return FALSE;
    }
  fp_dbg ("5e0a firmware: %s", firmware);
  return TRUE;
}

static void
open_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix5e0a *self = FPI_DEVICE_GOODIX5E0A (device);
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
        /* 5e0a CMD 0xe4: length + offset + flags + reserved (4B LE each),
         * unlike the generic flags+length framing. The reply carries
         * the stored PSK itself (not a PMK hash), so check it directly
         * against the profile PSK. */
        guint8 payload[16] = { 0 };
        FP_WRITE_UINT32_LE (payload, GOODIX5E0A_PSK_LEN);
        FP_WRITE_UINT32_LE (payload + 4, 0);
        FP_WRITE_UINT32_LE (payload + 8, GOODIX5E0A_PSK_FLAGS);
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
        if (payload_len != 1 + 8 + GOODIX5E0A_PSK_LEN || payload[0] != 0)
          {
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_PROTO,
                                 "Invalid 5e0a preset-PSK read reply");
            goto failure;
          }
        if (memcmp (payload + 9, goodix5e0a_psk, GOODIX5E0A_PSK_LEN))
          {
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_NOT_SUPPORTED,
                                 "5e0a sensor PSK does not match the "
                                 "expected PSK");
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
                                 "5e0a reset failed");
            goto failure;
          }
        if (FP_READ_UINT16_LE (payload + 1) != GOODIX5E0A_RESET_NUMBER)
          {
            g_set_error (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                         "Invalid 5e0a reset number: %u",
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
                                 "Invalid 5e0a TLS connect reply count");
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
                                   "5e0a TLS produced no server flight");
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
                                 "Invalid 5e0a TLS handshake reply count");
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
                                 "5e0a TLS handshake did not complete");
            goto failure;
          }

        server_flight = goodix_tls_session_drain (self->tls_session,
                                                  &error);
        if (!server_flight || server_flight->len == 0)
          {
            if (!error)
              g_set_error_literal (&error, FP_DEVICE_ERROR,
                                   FP_DEVICE_ERROR_PROTO,
                                   "5e0a TLS produced no final flight");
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
      {
        /* PR #42 enables the chip after config upload (0x96, {1}). */
        guint8 enable = 1;
        start_command (ssm, 0x96, &enable, 1, 1);
      }
      break;

    case OPEN_DRV_CHECK:
      if (!check_command_replies (self, 0x96, 1, NULL, NULL, &error))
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

static void release_interface (FpiDeviceGoodix5e0a *self, GError **error);

static void
open_complete (FpiSsm *ssm, FpDevice *device, GError *error)
{
  FpiDeviceGoodix5e0a *self = FPI_DEVICE_GOODIX5E0A (device);

  if (error)
    {
      g_clear_pointer (&self->tls_session, goodix_tls_session_free);
      explicit_bzero (self->tls_psk, sizeof (self->tls_psk));
      release_interface (self, NULL);
    }

  fpi_image_device_open_complete (FP_IMAGE_DEVICE (self), error);
}

static void
release_interface (FpiDeviceGoodix5e0a *self, GError **error)
{
  if (self->claimed)
    {
      GUsbDevice *usb = fpi_device_get_usb_device (FP_DEVICE (self));
      g_usb_device_release_interface (usb, self->interface_number, 0, error);
      self->claimed = FALSE;
    }
}

static gboolean
claim_and_validate_interface (FpiDeviceGoodix5e0a *self,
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
                           "5e0a USB interface or bulk endpoints are missing");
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
  FpiDeviceGoodix5e0a *self = FPI_DEVICE_GOODIX5E0A (device);
  g_autoptr(GError) error = NULL;

  /* PR #42 ships a single device-specific PSK; no key-file indirection. */
  memcpy (self->tls_psk, goodix5e0a_psk, sizeof (self->tls_psk));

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
  FpiDeviceGoodix5e0a *self = FPI_DEVICE_GOODIX5E0A (device);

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
  FpiDeviceGoodix5e0a *self = FPI_DEVICE_GOODIX5E0A (device);

  if (!self->tls_session || !goodix_tls_session_is_ready (self->tls_session))
    {
      fpi_image_device_activate_complete (
        device,
        fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                  "5e0a session is not initialized"));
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
  FpiDeviceGoodix5e0a *self = FPI_DEVICE_GOODIX5E0A (device);

  self->deactivating = TRUE;
  reset_touch_frames (self);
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
  SCAN_SESSION_AE,
  SCAN_SESSION_D6,
  SCAN_SESSION_D6_CHECK,
  SCAN_FDT_DOWN,
  SCAN_GET_IMAGE,
  SCAN_DELIVER,
  SCAN_FDT_UP_1,
  SCAN_UP_AE,
  SCAN_FDT_UP_2,
  SCAN_FDT_UP_2_CHECK,
  SCAN_NUM_STATES,
};

/* ---- capture: one 0x20 image request, decrypted via the session ---- */

static void
capture_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix5e0a *self = FPI_DEVICE_GOODIX5E0A (device);
  g_autoptr(GError) error = NULL;

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case 0: /* SEND */
      start_command (ssm, 0x20, goodix5e0a_img_payload,
                     sizeof (goodix5e0a_img_payload), 2);
      break;

    case 1: /* DECRYPT */
      {
        const guint8 *tls_payload;
        gsize tls_len;
        GByteArray *reply;
        g_autoptr(GByteArray) plaintext = g_byte_array_sized_new (
          GOODIX5E0A_FRAME_WIRE_BYTES);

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

        while (plaintext->len < GOODIX5E0A_FRAME_WIRE_BYTES)
          {
            guint8 buffer[GOODIX5E0A_FRAME_WIRE_BYTES];
            gssize length = goodix_tls_session_read (
              self->tls_session, buffer,
              GOODIX5E0A_FRAME_WIRE_BYTES - plaintext->len, &error);

            if (length > 0)
              {
                g_byte_array_append (plaintext, buffer, length);
                continue;
              }

            if (length == 0)
              {
                g_set_error_literal (&error, FP_DEVICE_ERROR,
                                     FP_DEVICE_ERROR_PROTO,
                                     "Incomplete 5e0a TLS image record");
                goto capture_failure;
              }

            goto capture_failure;
          }

        if (!goodix5e0a_unpack_wire_frame (plaintext->data,
                                           GOODIX5E0A_FRAME_WIRE_BYTES,
                                           self->last_frame, &error))
          goto capture_failure;

        fpi_ssm_mark_completed (ssm);
        break;
      }

    invalid_capture:
      g_set_error_literal (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Invalid 5e0a capture reply count");
    capture_failure:
      fpi_ssm_mark_failed (ssm, g_steal_pointer (&error));
      break;

    default:
      g_assert_not_reached ();
    }
}

/* Capture one frame as a sub-SSM of @parent; on completion the decoded
 * frame is in self->last_frame. */
static void
start_capture (FpiSsm *parent)
{
  FpiSsm *child = fpi_ssm_new (fpi_ssm_get_device (parent),
                               capture_run_state, 2);
  fpi_ssm_start_subsm (parent, child);
}

/* Re-base the blocked wire frame (80 blocks of 132 bytes, 96 packed
 * pixel bytes each, plus a 4-byte footer) into the contiguous packed
 * buffer goodix_tls_image_unpack_frame() expects, then unpack via the
 * GOODIX5E0A_GEOMETRY descriptor. Returns FALSE with @error set when
 * the wire frame is too short. */
static gboolean
goodix5e0a_unpack_wire_frame (const guint8 *wire,
                              gsize         wire_len,
                              guint16      *frame,
                              GError      **error)
{
  g_autofree guint8 *packed = NULL;

  if (wire_len < GOODIX5E0A_FRAME_WIRE_BYTES)
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                   "Truncated 5e0a wire frame: %" G_GSIZE_FORMAT " bytes",
                   wire_len);
      return FALSE;
    }

  packed = g_new (guint8, GOODIX5E0A_ACT_BYTES);
  for (guint32 block = 0; block < GOODIX5E0A_FRAME_BLOCKS; block++)
    memcpy (packed + (gsize) block * GOODIX5E0A_BLOCK_ACTIVE_BYTES,
            wire + (gsize) block * GOODIX5E0A_BLOCK_BYTES,
            GOODIX5E0A_BLOCK_ACTIVE_BYTES);

  return goodix_tls_image_unpack_frame (&GOODIX5E0A_GEOMETRY, packed,
                                       GOODIX5E0A_ACT_BYTES, frame, error);
}

/* ---- image pipeline: ported from PR #42 process_raw_frame ---- */

static double
goodix5e0a_axis_correlation (const guint16 *pix,
                              int            width,
                              int            height,
                              int            dx,
                              int            dy)
{
  double sum_a = 0.0, sum_b = 0.0;
  guint count = 0;
  double mean_a, mean_b, covariance = 0.0, variance_a = 0.0, variance_b = 0.0;
  double denominator;

  for (int y = 0; y + dy < height; y++)
    for (int x = 0; x + dx < width; x++)
      {
        sum_a += pix[y * width + x];
        sum_b += pix[(y + dy) * width + x + dx];
        count++;
      }

  if (count == 0)
    return 0.0;

  mean_a = sum_a / count;
  mean_b = sum_b / count;

  for (int y = 0; y + dy < height; y++)
    for (int x = 0; x + dx < width; x++)
      {
        double a = pix[y * width + x] - mean_a;
        double b = pix[(y + dy) * width + x + dx] - mean_b;
        covariance += a * b;
        variance_a += a * a;
        variance_b += b * b;
      }

  denominator = sqrt (variance_a * variance_b);
  return denominator > 1e-6 ? covariance / denominator : 0.0;
}

static FpImage *
process_raw_frame (guint16 *pix)
{
  const int W = GOODIX5E0A_WIDTH;
  const int H = GOODIX5E0A_HEIGHT;
  const int dst_w = GOODIX5E0A_SCALED_WIDTH;
  const int dst_h = GOODIX5E0A_SCALED_HEIGHT;

  guint16 min_v = 65535, max_v = 0;
  guint active = 0;
  guint16 range = 0;
  double horizontal_corr, vertical_corr, horizontal_lag4_corr;
  g_autofree float *residual = NULL;
  float residual_min = G_MAXFLOAT;
  float residual_max = -G_MAXFLOAT;
  float residual_range;
  g_autofree guint8 *normalized = NULL;
  FpImage *scaled = NULL;

  for (int r = 0; r < H; ++r)
    {
      for (int c = 0; c < W; ++c)
        {
          guint16 v = pix[r * W + c];
          if (v > 30)
            {
              active++;
              if (v < min_v)
                min_v = v;
              if (v > max_v)
                max_v = v;
            }
        }
    }

  if (min_v == 65535)
    min_v = 0;
  range = (max_v > min_v) ? (max_v - min_v) : 1;

  horizontal_corr = goodix5e0a_axis_correlation (pix, W, H, 1, 0);
  vertical_corr = goodix5e0a_axis_correlation (pix, W, H, 0, 1);
  horizontal_lag4_corr = goodix5e0a_axis_correlation (pix, W, H, 4, 0);

  fp_dbg ("frame stats: active=%u, min_v=%u, max_v=%u, range=%u, "
          "h_corr=%.3f, v_corr=%.3f, h_lag4_corr=%.3f",
          active, min_v, max_v, range,
          horizontal_corr, vertical_corr, horizontal_lag4_corr);

  if (active < 64 || range < 8)
    return NULL;

  /* Remove the slowly varying pressure/offset field before global
   * scaling. A 3x3 local mean is the smallest window that removes
   * this field without averaging across a full ridge period. */
  residual = g_new (float, GOODIX5E0A_FRAME_SIZE);
  for (int y = 0; y < H; y++)
    {
      for (int x = 0; x < W; x++)
        {
          guint32 local_sum = 0;
          guint local_count = 0;
          float value;
          for (int yy = MAX (0, y - 1); yy <= MIN (H - 1, y + 1); yy++)
            for (int xx = MAX (0, x - 1); xx <= MIN (W - 1, x + 1); xx++)
              {
                local_sum += pix[yy * W + xx];
                local_count++;
              }

          value = pix[y * W + x] - (float) local_sum / local_count;
          residual[y * W + x] = value;
          residual_min = MIN (residual_min, value);
          residual_max = MAX (residual_max, value);
        }
    }

  residual_range = residual_max - residual_min;
  fp_dbg ("local contrast: min=%.2f max=%.2f range=%.2f window=3x3 gain=%.2f",
          residual_min, residual_max, residual_range,
          GOODIX5E0A_CONTRAST_GAIN);
  if (residual_range < 1.0f)
    return NULL;

  normalized = g_new (guint8, GOODIX5E0A_FRAME_SIZE);
  for (guint i = 0; i < GOODIX5E0A_FRAME_SIZE; i++)
    {
      int value = (int) roundf (128.0f + residual[i] * GOODIX5E0A_CONTRAST_GAIN);
      normalized[i] = (guint8) CLAMP (value, 0, 255);
    }

  /* 2x bilinear upscale. Use FPI_IMAGE_COLORS_INVERTED for capacitive
   * ridges (high ADC = black). Omit FPI_IMAGE_PARTIAL so
   * remove_perimeter_pts=0 retains edge minutiae. */
  scaled = fp_image_new (dst_w, dst_h);
  scaled->flags = FPI_IMAGE_COLORS_INVERTED;
  scaled->ppmm = GOODIX5E0A_PPMM;

  for (int y = 0; y < dst_h; y++)
    {
      float src_y = (y + 0.5f) * 0.5f - 0.5f;
      int y0, y1;
      float y_frac;

      if (src_y < 0.0f)
        src_y = 0.0f;
      y0 = (int) src_y;
      y1 = (y0 + 1 < H) ? y0 + 1 : y0;
      y_frac = src_y - (float) y0;

      for (int x = 0; x < dst_w; x++)
        {
          float src_x = (x + 0.5f) * 0.5f - 0.5f;
          int x0, x1;
          float x_frac, top, bot, val;
          int norm;

          if (src_x < 0.0f)
            src_x = 0.0f;
          x0 = (int) src_x;
          x1 = (x0 + 1 < W) ? x0 + 1 : x0;
          x_frac = src_x - (float) x0;

          top = (float) normalized[y0 * W + x0] * (1.0f - x_frac) +
                (float) normalized[y0 * W + x1] * x_frac;
          bot = (float) normalized[y1 * W + x0] * (1.0f - x_frac) +
                (float) normalized[y1 * W + x1] * x_frac;
          val = top * (1.0f - y_frac) + bot * y_frac;
          norm = (int) roundf (val);
          scaled->data[y * dst_w + x] = (guint8) CLAMP (norm, 0, 255);
        }
    }

  fp_dbg ("scaled image: %dx%d flags=0x%02x active=%u range=%u ppmm=%.3f",
          scaled->width, scaled->height, scaled->flags, active, range,
          scaled->ppmm);
  return scaled;
}

static guint
goodix5e0a_count_minutiae (FpImage *img)
{
  int w, h;
  unsigned char *buf;
  LFSPARMS parms = g_lfsparms_V2;
  double ppmm;
  MINUTIAE *minutiae = NULL;
  int *qmap = NULL, *dmap = NULL, *lcmap = NULL, *lfmap = NULL, *hcmap = NULL;
  int mw, mh, bw, bh, bd;
  unsigned char *bdata = NULL;
  int ret;
  guint count;

  if (!img || !img->data)
    return 0;

  w = img->width;
  h = img->height;
  buf = g_memdup2 (img->data, w * h);

  if (img->flags & FPI_IMAGE_COLORS_INVERTED)
    for (int i = 0; i < w * h; i++)
      buf[i] = 255 - buf[i];

  parms.remove_perimeter_pts = 0;
  ppmm = img->ppmm > 0 ? img->ppmm : (500.0 / 25.4);

  ret = get_minutiae (&minutiae, &qmap, &dmap, &lcmap, &lfmap, &hcmap,
                      &mw, &mh, &bdata, &bw, &bh, &bd,
                      buf, w, h, 8, ppmm, &parms);
  count = (ret == 0 && minutiae) ? minutiae->num : 0;

  g_free (buf);
  if (minutiae)
    free_minutiae (minutiae);
  if (qmap)
    g_free (qmap);
  if (dmap)
    g_free (dmap);
  if (lcmap)
    g_free (lcmap);
  if (lfmap)
    g_free (lfmap);
  if (hcmap)
    g_free (hcmap);
  if (bdata)
    g_free (bdata);

  return count;
}

/* Score callback for the best-of-N selector: minutiae count. */
static guint
goodix5e0a_score_minutiae (FpImage *img, gpointer user_data)
{
  (void) user_data;
  return goodix5e0a_count_minutiae (img);
}

static void
reset_touch_frames (FpiDeviceGoodix5e0a *self)
{
  goodix_tls_bestofn_reset (&self->bestofn);
  self->retry_guard = FALSE;
  self->retry_guard_mono = 0;
}

/* Keep the best frame of a 3-frame burst (verify/identify). Returns
 * TRUE when another capture is needed, FALSE when the burst is done
 * and the caller should claim the best frame. */
static gboolean
keep_best_frame (FpiDeviceGoodix5e0a *self, FpImage *img,
                 guint active, guint range)
{
  goodix_tls_bestofn_offer (&self->bestofn, img);
  fp_dbg ("frame %u/%u: active=%u range=%u minutiae=%u",
          self->bestofn.offered, (guint) GOODIX5E0A_FRAMES_PER_TOUCH,
          active, range, goodix_tls_bestofn_last_score (&self->bestofn));
  return goodix_tls_bestofn_need_more (&self->bestofn);
}

/* Deliver one captured frame. Enroll uses every frame directly (with
 * a minutiae quality floor); verify/identify keep the best of a
 * 3-frame burst. */
static void
deliver_frame (FpiDeviceGoodix5e0a *self, FpiSsm *ssm)
{
  FpDevice *dev = FP_DEVICE (self);
  FpiDeviceAction action = fpi_device_get_current_action (dev);
  FpImage *img;
  guint active = 0;
  guint16 frame_min = 65535, frame_max = 0;
  guint frame_range = 0;

  for (guint i = 0; i < GOODIX5E0A_FRAME_SIZE; i++)
    {
      if (self->last_frame[i] > 30)
        {
          active++;
          if (self->last_frame[i] < frame_min)
            frame_min = self->last_frame[i];
          if (self->last_frame[i] > frame_max)
            frame_max = self->last_frame[i];
        }
    }
  frame_range = (frame_min != 65535 && frame_max > frame_min)
                ? (guint) (frame_max - frame_min) : 0;

  img = process_raw_frame (self->last_frame);

  if (action == FPI_DEVICE_ACTION_ENROLL)
    {
      guint minutiae_count;

      if (img == NULL)
        {
          fp_dbg ("enrollment touch rejected: poor frame quality");
          fpi_image_device_retry_scan (FP_IMAGE_DEVICE (dev),
                                       FP_DEVICE_RETRY_TOO_SHORT);
          fpi_ssm_jump_to_state (ssm, SCAN_GET_IMAGE);
          return;
        }
      minutiae_count = goodix5e0a_count_minutiae (img);
      fp_dbg ("enrollment quality check: minutiae_count=%u (floor=%d)",
              minutiae_count, GOODIX5E0A_ENROLL_MIN_MINUTIAE);
      if (minutiae_count < GOODIX5E0A_ENROLL_MIN_MINUTIAE)
        {
          fp_dbg ("enrollment touch rejected: minutiae_count=%u < %d",
                  minutiae_count, GOODIX5E0A_ENROLL_MIN_MINUTIAE);
          g_object_unref (img);
          fpi_image_device_retry_scan (FP_IMAGE_DEVICE (dev),
                                       FP_DEVICE_RETRY_TOO_SHORT);
          fpi_ssm_jump_to_state (ssm, SCAN_GET_IMAGE);
          return;
        }
    }
  else if (GOODIX5E0A_BEST_OF_N)
    {
      if (keep_best_frame (self, img, active, frame_range))
        {
          fpi_ssm_jump_to_state (ssm, SCAN_GET_IMAGE);
          return;
        }
      img = goodix_tls_bestofn_claim (&self->bestofn);
      if (img == NULL)
        {
          fpi_image_device_retry_scan (FP_IMAGE_DEVICE (dev),
                                       FP_DEVICE_RETRY_TOO_SHORT);
          fpi_ssm_jump_to_state (ssm, SCAN_GET_IMAGE);
          return;
        }
    }

#ifdef GOODIX5E0A_USE_TOUCH
  {
    g_autoptr(GError) touch_err = NULL;
    guint nfeats = 0;
    gboolean ok;

    if (img->width == GOODIX5E0A_WIDTH && img->height == GOODIX5E0A_HEIGHT)
      ok = goodix_touch_attach_probe_u8 (img, &GOODIX_TOUCH_PROFILE_5E0A,
                                         img->data, &nfeats, &touch_err);
    else if (img->width == GOODIX5E0A_WIDTH * 2 && img->height == GOODIX5E0A_HEIGHT * 2)
      ok = goodix_touch_attach_probe_u8_half (img, &GOODIX_TOUCH_PROFILE_5E0A,
                                              img->data, &nfeats, &touch_err);
    else
      ok = FALSE;

    if (!ok)
      {
        fp_dbg ("5e0a goodix-touch retry (feats=%u%s%s)",
                nfeats, touch_err ? ": " : "",
                touch_err ? touch_err->message : "");
        g_object_unref (img);
        if (self->deactivating)
          {
            fpi_ssm_mark_completed (ssm);
            return;
          }
        fpi_image_device_retry_scan (FP_IMAGE_DEVICE (dev),
                                     FP_DEVICE_RETRY_CENTER_FINGER);
        if (self->scan_ssm == ssm)
          fpi_ssm_jump_to_state (ssm, SCAN_GET_IMAGE);
        return;
      }
  }
#endif /* GOODIX5E0A_USE_TOUCH */
  fpi_image_device_image_captured (FP_IMAGE_DEVICE (dev), img);
  /* Burst done: arm the finger-release wait (FDT_UP). */
  self->scan_ssm = NULL;
  self->retry_guard = TRUE;
  self->retry_guard_mono = g_get_monotonic_time ();
  fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (dev), FALSE);
  fpi_ssm_jump_to_state (ssm, SCAN_FDT_UP_2);
}

/* ---- scan ---- */

/* After a touch, wait for finger release. On timeout while the
 * retry guard is held, re-issue FDT_UP (the finger is still down);
 * otherwise complete the scan. */
static void
scan_fdt_up_check (FpiDeviceGoodix5e0a *self, FpiSsm *ssm)
{
  fp_dbg ("finger release detected");
  if (self->retry_guard)
    {
      /* Finger released: clear the guard and re-arm FDT DOWN. */
      self->retry_guard = FALSE;
      fpi_ssm_jump_to_state (ssm, SCAN_FDT_DOWN);
      return;
    }

  self->scan_ssm = NULL;
  fpi_ssm_mark_completed (ssm);
  fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), FALSE);
}

static void
scan_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix5e0a *self = FPI_DEVICE_GOODIX5E0A (device);
  g_autoptr(GError) error = NULL;

  if (self->deactivating)
    {
      fpi_ssm_mark_completed (ssm);
      return;
    }

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case SCAN_SESSION_AE:
      /* Query MCU state (payload {0x00,0x01,0x00}), tolerate errors. */
      start_command (ssm, 0xae, goodix5e0a_query_ae,
                     sizeof (goodix5e0a_query_ae), 0);
      break;

    case SCAN_SESSION_D6:
      if (self->session_started)
        {
          fpi_ssm_jump_to_state (ssm,
                                 self->retry_guard ? SCAN_FDT_UP_1
                                                  : SCAN_FDT_DOWN);
          return;
        }
      start_command (ssm, GOODIX5E0A_CMD_SESSION_D6, goodix5e0a_session_d6,
                     sizeof (goodix5e0a_session_d6), 2);
      break;

    case SCAN_SESSION_D6_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;
        if (!check_command_replies (self, GOODIX5E0A_CMD_SESSION_D6, 2,
                                    &payload, &payload_len, &error))
          goto failure;
        self->session_started = TRUE;
      }
      fpi_ssm_next_state (ssm);
      break;

    case SCAN_FDT_DOWN:
      /* Blocking wait for the MCU capacitive touch interrupt: use a
       * long USB timeout so an idle wait is not mistaken for an error;
       * the scan is aborted by deactivate/cancel. */
      {
        start_command_timeout (ssm, 0x32, goodix5e0a_down_s12,
                                sizeof (goodix5e0a_down_s12), 2,
                                GOODIX5E0A_USB_TIMEOUT * 20);
      }
      break;

    case SCAN_GET_IMAGE:
      start_capture (ssm);
      break;

    case SCAN_DELIVER:
      deliver_frame (self, ssm);
      break;

    case SCAN_FDT_UP_1:
      /* Non-blocking FDT_UP arming; ignore the outcome. */
      start_command (ssm, 0x34, goodix5e0a_up_u01,
                     sizeof (goodix5e0a_up_u01), 0);
      break;

    case SCAN_UP_AE:
      start_command (ssm, 0xae, goodix5e0a_query_ae,
                     sizeof (goodix5e0a_query_ae), 0);
      break;

    case SCAN_FDT_UP_2:
      start_command_timeout (ssm, 0x34, goodix5e0a_up_u01,
                             sizeof (goodix5e0a_up_u01), 2,
                             self->retry_guard ? 2000 : 5000);
      break;

    case SCAN_FDT_UP_2_CHECK:
      /* The exchange already validated the ACK; a timeout surfaces as
       * an exchange failure handled by the parent, so here we only
       * need the release bookkeeping. */
      if (!check_command_replies (self, 0x34, 2, NULL, NULL, &error))
        {
          /* FDT_UP reply missing/failed: treat as still-down only
           * while the retry guard is held, else finish. */
          if (self->retry_guard &&
              g_get_monotonic_time () - self->retry_guard_mono <= 30 * G_USEC_PER_SEC)
            {
              g_clear_error (&error);
              fpi_ssm_jump_to_state (ssm, SCAN_FDT_UP_2);
              break;
            }
          g_clear_error (&error);
        }
      scan_fdt_up_check (self, ssm);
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
  FpiDeviceGoodix5e0a *self = FPI_DEVICE_GOODIX5E0A (device);

  self->scan_ssm = NULL;
  reset_touch_frames (self);
  self->session_started = FALSE;

  if (error)
    {
      fp_err ("5e0a scan failed: %s", error->message);
      if (self->deactivating)
        {
          fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), FALSE);
          fpi_image_device_deactivate_complete (FP_IMAGE_DEVICE (self), error);
        }
      else
        fpi_image_device_session_error (FP_IMAGE_DEVICE (self), error);
      return;
    }
  fp_dbg ("finished scan stage");
  if (self->deactivating)
    fpi_image_device_deactivate_complete (FP_IMAGE_DEVICE (self), NULL);
}

static void
start_scan (FpiDeviceGoodix5e0a *self)
{
  if (self->scan_ssm || self->deactivating)
    return;

  if (self->retry_guard &&
      g_get_monotonic_time () - self->retry_guard_mono > 2 * G_USEC_PER_SEC)
    self->retry_guard = FALSE;

  reset_touch_frames (self);
  self->session_started = FALSE;
  self->scan_ssm = fpi_ssm_new (FP_DEVICE (self), scan_run_state,
                                SCAN_NUM_STATES);
  fpi_ssm_start (self->scan_ssm, scan_complete);
}

static void
dev_change_state (FpImageDevice *device, FpiImageDeviceState state)
{
  FpiDeviceGoodix5e0a *self = FPI_DEVICE_GOODIX5E0A (device);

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
  { .vid = 0x27c6, .pid = 0x5e0a },
  { .vid = 0, .pid = 0, .driver_data = 0 },
};

static void
fpi_device_goodix5e0a_init (FpiDeviceGoodix5e0a *self)
{
  self->rx_buffer = g_byte_array_new ();
  self->config = g_byte_array_new ();
  g_byte_array_append (self->config, goodix5e0a_config,
                       sizeof (goodix5e0a_config));
  self->state = FPI_IMAGE_DEVICE_STATE_INACTIVE;
  goodix_tls_bestofn_init (&self->bestofn,
                           GOODIX5E0A_FRAMES_PER_TOUCH,
                           goodix5e0a_score_minutiae, self);
}

static void
fpi_device_goodix5e0a_finalize (GObject *object)
{
  FpiDeviceGoodix5e0a *self = FPI_DEVICE_GOODIX5E0A (object);

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  g_clear_object (&self->io_cancellable);
  g_clear_pointer (&self->rx_buffer, g_byte_array_unref);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  g_clear_pointer (&self->config, g_byte_array_unref);
  reset_touch_frames (self);

  G_OBJECT_CLASS (fpi_device_goodix5e0a_parent_class)->finalize (object);
}

static void
fpi_device_goodix5e0a_class_init (FpiDeviceGoodix5e0aClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  FpDeviceClass *device_class = FP_DEVICE_CLASS (klass);
  FpImageDeviceClass *image_class = FP_IMAGE_DEVICE_CLASS (klass);

  object_class->finalize = fpi_device_goodix5e0a_finalize;

  device_class->id = FP_COMPONENT;
  device_class->full_name = "Goodix 27c6:5e0a";
  device_class->type = FP_DEVICE_TYPE_USB;
  device_class->id_table = id_table;
#ifdef GOODIX5E0A_USE_TOUCH
  device_class->nr_enroll_stages = GOODIX_TOUCH_PROFILE_5E0A.enroll_max_frames;
#else
  device_class->nr_enroll_stages = 5;
#endif /* GOODIX5E0A_USE_TOUCH */
  device_class->scan_type = FP_SCAN_TYPE_PRESS;
  device_class->temp_hot_seconds = -1; /* Disable thermal watchdog */

  image_class->bz3_threshold = 14;
#ifdef GOODIX5E0A_USE_TOUCH
  image_class->algorithm = FPI_PRINT_GOODIX_TOUCH;
#elif defined(HAVE_SIGFM)
  image_class->algorithm = FPI_PRINT_SIGFM;
#endif /* GOODIX5E0A_USE_TOUCH / HAVE_SIGFM */
  image_class->img_width = GOODIX5E0A_SCALED_WIDTH;
  image_class->img_height = GOODIX5E0A_SCALED_HEIGHT;

  image_class->img_open = dev_open;
  image_class->img_close = dev_close;
  image_class->activate = dev_activate;
  image_class->change_state = dev_change_state;
  image_class->deactivate = dev_deactivate;
  device_class->cancel = dev_cancel;

  fpi_device_class_auto_initialize_features (device_class);
}
