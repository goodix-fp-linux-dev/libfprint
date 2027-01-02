/*
 * Goodix GF3206 (27c6:55a2) driver for libfprint
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * Protocol, command set, config/OTP calibration, and image/frame format
 * reverse-engineered from the Goodix GF3206 (27c6:55a2) by the community
 * projects goodix-fp-dump and tlambertz/goodix-fingerprint-reversing, and
 * validated against the mfat/goodix-55a2-linux out-of-tree bridge driver.
 */

#define FP_COMPONENT "goodix55a2"

#include "drivers_api.h"
#include "goodix55a2.h"
#include "goodix55a2-secrets.h"
#include "goodix-tls-image.h"
#include "goodix-tls-session.h"
#include "goodix-tls-config.h"
#include "goodix-tls-nngate.h"
#ifdef HAVE_GOODIX_ENCLAVE
#include "goodix-enclave/goodix-enclave.h"
#endif /* HAVE_GOODIX_ENCLAVE */
#ifdef GOODIX55A2_USE_TOUCH
#include "goodix-touch/goodix-touch.h"
#endif /* GOODIX55A2_USE_TOUCH */

#include "fpi-assembling.h"
#include "fpi-byte-utils.h"
#include "fpi-log.h"
#include "fp-image-device-private.h"

#include <string.h>

#define GOODIX55A2_CAL_CACHE_PATH "/var/lib/fprint/goodix55a2-calibration.bin"
#define GOODIX55A2_CAL_CACHE_MAGIC "GX55A2CL"
/* Empty GF3206 baseline measured mean=2577.3 std=124.3; finger-on measured
 * mean=1465.4 std=271.6. Reject finger-polluted baselines in cache I/O. */
#define GOODIX55A2_CAL_MIN_EMPTY_MEAN 1900.0
#define GOODIX55A2_CAL_MAX_EMPTY_STD 210.0

#define GOODIX55A2_MAX_TRANSFER 32768
#define GOODIX55A2_USB_TIMEOUT 3000
#define GOODIX55A2_CAPTURE_INTERVAL_MS 56
#define GOODIX55A2_CALIBRATION_MAX_DEVIATION 24.0
#define GOODIX55A2_CALIBRATION_MAX_ATTEMPTS 3
#define GOODIX55A2_CALIBRATION_RETRY_SETTLE_MS 120
#define GOODIX55A2_PPMM (500.0 / 25.4)

#define GOODIX55A2_FINGER_ON_MEAN 18.0
#define GOODIX55A2_FINGER_ON_FRACTION 0.20
#define GOODIX55A2_FINGER_OFF_MEAN 10.0
#define GOODIX55A2_FINGER_OFF_FRACTION 0.12
#define GOODIX55A2_FINGER_ON_FRAMES 2
#define GOODIX55A2_FINGER_OFF_FRAMES 3
#if defined(HAVE_GOODIX_ENCLAVE) || defined(GOODIX55A2_USE_TOUCH)
#define GOODIX55A2_TOUCH_MIN_FEATURES 12u
#define GOODIX55A2_TOUCH_GOOD_FEATURES 48u
#define GOODIX55A2_TOUCH_GOOD_MEAN 100.0
#define GOODIX55A2_TOUCH_MAX_SAT0_PCT 20u
#define GOODIX55A2_TOUCH_BEST_WINDOW 3u
#define GOODIX55A2_TOUCH_MAX_FRAMES 8u
#endif /* HAVE_GOODIX_ENCLAVE || GOODIX55A2_USE_TOUCH */

typedef struct
{
  guint8        command;
  const guint8 *payload;
  gsize         payload_len;
  guint         reply_count;
} Goodix55a2Command;

typedef struct
{
  GByteArray *packet;
  gsize       write_offset;
  guint       reply_count;
  guint       replies_received;
} Goodix55a2Exchange;

struct _FpiDeviceGoodix55a2
{
  FpImageDevice parent;

  gboolean       claimed;
  guint8         interface_number;
  guint8         bulk_in;
  guint8         bulk_out;
  guint          open_recovery_attempts;
  guint          scan_recovery_attempts;
  gboolean       scan_recovery_pending;
  gboolean       deactivating;
  gboolean       deactivate_completed;
  gboolean       deactivate_in_progress;
  gboolean       scan_delayed;
  FpiImageDeviceState state;
  FpiSsm        *scan_ssm;
  GCancellable  *io_cancellable;

  gboolean       led_available;
  gboolean       led_active;
  gboolean       led_started;
  gboolean       led_orange;
  gboolean       led_target_orange;
  gboolean       led_sending;
  gint64         led_last_toggle;

  GByteArray    *rx_buffer;
  GPtrArray     *last_replies;
  GByteArray    *config;

  GoodixTlsSession *tls_session;
  guint8         tls_psk[GOODIX55A2_PSK_LEN];
  guint8         expected_pmk_hash[GOODIX55A2_PSK_LEN];
  gboolean       psk_custom;
  gboolean       psk_reset_active;

  guint          calibration_index;
  guint          calibration_target;
  guint          calibration_attempts;
  guint16       *calibration_frames;
  gboolean       calibration_cached;
  gboolean       calibration_valid;
  guint16       *baseline;
  guint16       *kr_q13;
  guint16       *raw;
  guint16       *corrected;
  guint8         trailer[GOODIX55A2_FRAME_TRAILER_SIZE];

  gint64         last_capture_start;
  guint          finger_on_count;
  guint          finger_off_count;
  GSList        *swipe_frames;
  guint          swipe_frame_count;
  guint          swipe_raw_count;
  guint8         last_stripe[GOODIX55A2_STRIPE_PIXELS];
  gboolean       have_last_stripe;
#if defined(HAVE_GOODIX_ENCLAVE)
  gboolean             touch_have_best;
  guint8               touch_best_stripe[GOODIX55A2_STRIPE_PIXELS];
  GoodixEnclaveFeature touch_best_feats[GOODIX_ENCLAVE_MAX_FEATURES];
  guint                touch_best_nfeats;
  gint                 touch_best_score;
#elif defined(GOODIX55A2_USE_TOUCH)
  gboolean             touch_have_best;
  guint8               touch_best_stripe[GOODIX55A2_STRIPE_PIXELS];
  GoodixTouchProbe    *touch_best_probe;
  guint                touch_best_nfeats;
  gint                 touch_best_score;
#endif /* HAVE_GOODIX_ENCLAVE / GOODIX55A2_USE_TOUCH */
};

G_DECLARE_FINAL_TYPE (FpiDeviceGoodix55a2, fpi_device_goodix55a2,
                      FPI, DEVICE_GOODIX55A2, FpImageDevice)
G_DEFINE_TYPE (FpiDeviceGoodix55a2, fpi_device_goodix55a2,
               FP_TYPE_IMAGE_DEVICE)

static const guint8 expected_firmware[] = "GF3206_RTSEC_APP_10056";

static const guint8 nop_payload[] = { 0x00, 0x00, 0x00, 0x00 };
static const guint8 firmware_payload[] = { 0x00, 0x00 };
static const guint8 pmk_query_payload[] = {
  0x07, 0x00, 0x02, 0xbb, 0x00, 0x00, 0x00, 0x00,
};

/* Preset-PSK write (command 0xe0), identical to the standalone
 * goodix55a2-psk-tool and the former provisioning tool: first the fixed
 * PSK identity TLV, then the 8-byte write header plus the 96-byte
 * white-box blob (TLV length 0x60) that provisions the well-known
 * all-zero PSK. The driver only sends these after an explicit, one-shot
 * administrator consent token (see goodix55a2-psk-provision.h). */
static const guint8 psk_id_payload[] = {
  0x02, 0x00, 0x01, 0xbb, 0x0e, 0x00, 0x00, 0x00,
  'A', 'A', 'A', 'A', 'B', 'B', 'B', 'B',
  'C', 'C', 'C', 'C', 'D', 'D',
};
static const guint8 psk_write_prefix[] = {
  0x03, 0x00, 0x01, 0xbb, 0x60, 0x00, 0x00, 0x00,
};
#define GOODIX55A2_ZERO_PSK_WB_LEN 96
static const gchar zero_psk_wb_hex[] =
  "ec35ae3abb45ed3f12c4751f1e5c2cc05b3c5452e9104d9f2a3118644f37a04b"
  "6fd66b1d97cf80f1345f76c84f03ff30bb51bf308f2a9875c41e6592cd2a2f9e"
  "60809b17b5316037b69bb2fa5d4c8ac31edb3394046ec06bbdacc57da6a756c5";

static const guint8 chip_config[] = {
  0x30, 0x11, 0x60, 0x71, 0x2c, 0x9d, 0x2c, 0xc9, 0x1c, 0xe5, 0x18, 0xfd,
  0x00, 0xfd, 0x00, 0xfd, 0x03, 0xba, 0x00, 0x00, 0x80, 0xca, 0x00, 0x06,
  0x00, 0x84, 0x00, 0xbe, 0xb2, 0x86, 0x00, 0xc5, 0xb9, 0x88, 0x00, 0xb5,
  0xad, 0x8a, 0x00, 0x9d, 0x95, 0x8c, 0x00, 0x00, 0xbe, 0x8e, 0x00, 0x00,
  0xc5, 0x90, 0x00, 0x00, 0xb5, 0x92, 0x00, 0x00, 0x9d, 0x94, 0x00, 0x00,
  0xaf, 0x96, 0x00, 0x00, 0xbf, 0x98, 0x00, 0x00, 0xb6, 0x9a, 0x00, 0x00,
  0xa7, 0xd2, 0x00, 0x00, 0x00, 0xd4, 0x00, 0x00, 0x00, 0xd6, 0x00, 0x00,
  0x00, 0xd8, 0x00, 0x00, 0x00, 0x12, 0x00, 0x03, 0x04, 0xd0, 0x00, 0x00,
  0x00, 0x70, 0x00, 0x00, 0x00, 0x72, 0x00, 0x78, 0x56, 0x74, 0x00, 0x34,
  0x12, 0x20, 0x00, 0x10, 0x40, 0x2a, 0x01, 0x02, 0x00, 0x22, 0x00, 0x01,
  0x20, 0x24, 0x00, 0x32, 0x00, 0x80, 0x00, 0x01, 0x04, 0x5c, 0x00, 0x00,
  0x01, 0x56, 0x00, 0x30, 0x48, 0x58, 0x00, 0x02, 0x00, 0x32, 0x00, 0x08,
  0x02, 0x66, 0x00, 0x00, 0x02, 0x7c, 0x00, 0x00, 0x38, 0x82, 0x00, 0x80,
  0x15, 0x2a, 0x01, 0x82, 0x03, 0x22, 0x00, 0x01, 0x20, 0x24, 0x00, 0x14,
  0x00, 0x80, 0x00, 0x01, 0x04, 0x5c, 0x00, 0x00, 0x01, 0x56, 0x00, 0x0c,
  0x24, 0x58, 0x00, 0x05, 0x00, 0x32, 0x00, 0x08, 0x02, 0x66, 0x00, 0x00,
  0x02, 0x7c, 0x00, 0x00, 0x38, 0x82, 0x00, 0x80, 0x16, 0x2a, 0x01, 0x08,
  0x00, 0x5c, 0x00, 0x80, 0x00, 0x54, 0x00, 0x00, 0x01, 0x62, 0x00, 0x38,
  0x04, 0x64, 0x00, 0x10, 0x00, 0x66, 0x00, 0x00, 0x02, 0x7c, 0x00, 0x01,
  0x38, 0x2a, 0x01, 0x08, 0x00, 0x5c, 0x00, 0x00, 0x01, 0x52, 0x00, 0x08,
  0x00, 0x54, 0x00, 0x00, 0x01, 0x66, 0x00, 0x00, 0x02, 0x7c, 0x00, 0x01,
  0x38, 0x00, 0xe8, 0x58,
};
static const guint8 fdt_mode[] = {
  0x0d, 0x01, 0x80, 0xa0, 0x80, 0x93, 0x80, 0x9b, 0x80, 0x94, 0x80,
  0x90, 0x80, 0x8f, 0x80, 0x94, 0x80, 0x8b, 0x80, 0x8a, 0x80, 0x83,
};

static const guint8 reset_payload[] = { 0x05, 0x14 };
static const guint8 zero_payload[] = { 0x00, 0x00 };
static const guint8 driver_state_payload[] = { 0x01, 0x00 };
static const guint8 capture_payload[] = { 0x01, 0x00 };
/* 00 00 32: firmware LED mode "near orange, side off" - three orange blinks
 * followed by steady orange for the duration of the capture session. The
 * pattern runs in firmware after this single command is acknowledged. */
static const guint8 led_pattern_payload[] = { 0x00, 0x00, 0x32 };
static const guint8 led_white_payload[] = { 0x01, 0x00, 0x32 };

static void
exchange_free (Goodix55a2Exchange *exchange)
{
  g_clear_pointer (&exchange->packet, g_byte_array_unref);
  g_free (exchange);
}

static void exchange_read_more (FpiSsm *ssm);
static void dev_open (FpImageDevice *device);
static void release_interface (FpiDeviceGoodix55a2 *self,
                               GError             **error);
static void clear_swipe_frames (FpiDeviceGoodix55a2 *self);
static void reset_usb_and_reopen (FpiDeviceGoodix55a2 *self,
                                  GError              *error);
static void run_scan_recovery_after_deactivate (FpiDeviceGoodix55a2 *self);
static void reset_usb_and_reopen_scan (FpiDeviceGoodix55a2 *self,
                                       GError              *error);

static GCancellable *
transfer_cancellable (FpiDeviceGoodix55a2 *self)
{
  if (self->io_cancellable)
    return self->io_cancellable;

  return fpi_device_get_cancellable (FP_DEVICE (self));
}

static void
exchange_write_cb (FpiUsbTransfer *transfer,
                   FpDevice       *device,
                   gpointer        user_data,
                   GError         *error)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (device);
  Goodix55a2Exchange *exchange = fpi_ssm_get_data (transfer->ssm);

  if (error)
    {
      /* A timed-out/failed write can leave partial bytes in rx_buffer.
       * Clear it so the next command doesn't glue stale data onto its reply. */
      g_byte_array_set_size (self->rx_buffer, 0);
      fpi_ssm_mark_failed (transfer->ssm, error);
      return;
    }
  if (transfer->actual_length != transfer->length)
    {
      g_byte_array_set_size (self->rx_buffer, 0);
      fpi_ssm_mark_failed (
        transfer->ssm,
        fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO,
                                  "Short GF3206 USB write (%" G_GSSIZE_FORMAT
                                  " of %" G_GSSIZE_FORMAT " bytes)",
                                  transfer->actual_length, transfer->length));
      return;
    }

  exchange->write_offset += transfer->actual_length;
  if (exchange->write_offset < exchange->packet->len)
    {
      FpiUsbTransfer *next = fpi_usb_transfer_new (device);
      gsize length = MIN ((gsize) 64,
                          exchange->packet->len - exchange->write_offset);

      fpi_usb_transfer_fill_bulk_full (
        next, self->bulk_out,
        g_memdup2 (exchange->packet->data + exchange->write_offset, length),
        length, g_free);
      next->ssm = transfer->ssm;
      next->short_is_error = TRUE;
      fpi_usb_transfer_submit (next, GOODIX55A2_USB_TIMEOUT,
                               transfer_cancellable (
                                 FPI_DEVICE_GOODIX55A2 (device)),
                               exchange_write_cb, NULL);
      return;
    }

  fpi_ssm_next_state (transfer->ssm);
}

static gboolean
exchange_consume_reply (FpiSsm *ssm)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (fpi_ssm_get_device (ssm));
  Goodix55a2Exchange *exchange = fpi_ssm_get_data (ssm);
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
  if (packet_len > GOODIX55A2_MAX_TRANSFER)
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
          /* Stray data (e.g. a 0xb2 image frame) can arrive after the
           * expected replies during TLS/scan exchanges. Discard it with a
           * warning instead of failing the whole exchange; the next command
           * starts with a clean rx_buffer. */
          fp_warn ("GF3206: discarding %" G_GSIZE_FORMAT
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
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (device);

  if (error)
    {
      /* A timed-out/failed exchange can leave partial bytes in rx_buffer.
       * Clear it so the next command doesn't glue stale data onto its reply,
       * which previously caused "Unknown Goodix reply type" / "Oversized"
       * replies and the "Deactivating image device while it is not idle"
       * wedge on re-open. */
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
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (fpi_ssm_get_device (ssm));
  FpiUsbTransfer *transfer;

  if (exchange_consume_reply (ssm))
    return;

  transfer = fpi_usb_transfer_new (FP_DEVICE (self));
  fpi_usb_transfer_fill_bulk (transfer, self->bulk_in,
                              GOODIX55A2_MAX_TRANSFER);
  transfer->ssm = ssm;
  transfer->short_is_error = FALSE;
  fpi_usb_transfer_submit (transfer, GOODIX55A2_USB_TIMEOUT,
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
exchange_run_state (FpiSsm *ssm,
                    FpDevice *device)
{
  Goodix55a2Exchange *exchange = fpi_ssm_get_data (ssm);

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case EXCHANGE_WRITE:
      {
        FpiUsbTransfer *transfer = fpi_usb_transfer_new (device);
        gsize length = MIN ((gsize) 64, exchange->packet->len);

        fpi_usb_transfer_fill_bulk_full (
          transfer, FPI_DEVICE_GOODIX55A2 (device)->bulk_out,
          g_memdup2 (exchange->packet->data, length), length, g_free);
        transfer->ssm = ssm;
        transfer->short_is_error = TRUE;
        fpi_usb_transfer_submit (transfer, GOODIX55A2_USB_TIMEOUT,
                                 transfer_cancellable (
                                   FPI_DEVICE_GOODIX55A2 (device)),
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
  FpiDeviceGoodix55a2 *self =
    FPI_DEVICE_GOODIX55A2 (fpi_ssm_get_device (parent));
  Goodix55a2Exchange *exchange = g_new0 (Goodix55a2Exchange, 1);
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
               guint8        command,
               const guint8 *payload,
               gsize         payload_len,
               guint         reply_count)
{
  g_autoptr(GByteArray) packet =
    goodix_tls_build_command (command, payload, payload_len);
  start_exchange (parent, packet, reply_count);
}

static gboolean
check_command_replies (FpiDeviceGoodix55a2 *self,
                       guint8                command,
                       guint                 reply_count,
                       const guint8        **response,
                       gsize                *response_len,
                       GError              **error)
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


enum capture_states
{
  CAPTURE_SEND,
  CAPTURE_DECRYPT,
  CAPTURE_NUM_STATES,
};

static void
capture_run_state (FpiSsm *ssm,
                   FpDevice *device)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (device);
  g_autoptr(GError) error = NULL;

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case CAPTURE_SEND:
      self->last_capture_start = g_get_monotonic_time ();
      start_command (ssm, 0x20, capture_payload, sizeof (capture_payload), 2);
      break;

    case CAPTURE_DECRYPT:
      {
        const guint8 *tls_payload;
        gsize tls_len;
        GByteArray *reply;
        g_autoptr(GByteArray) plaintext = g_byte_array_sized_new (
          GOODIX55A2_PLAINTEXT_SIZE);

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

        while (plaintext->len < GOODIX55A2_PLAINTEXT_SIZE)
          {
            guint8 buffer[GOODIX55A2_PLAINTEXT_SIZE];
            gssize length = goodix_tls_session_read (
              self->tls_session, buffer,
              GOODIX55A2_PLAINTEXT_SIZE - plaintext->len, &error);

            if (length > 0)
              {
                g_byte_array_append (plaintext, buffer, length);
                continue;
              }

            if (length == 0)
              {
                g_set_error_literal (&error, FP_DEVICE_ERROR,
                                     FP_DEVICE_ERROR_PROTO,
                                     "Incomplete GF3206 TLS image record");
                goto capture_failure;
              }

            goto capture_failure;
          }

        if (!goodix55a2_unpack_frame (plaintext->data,
                                      GOODIX55A2_PACKED_FRAME_SIZE,
                                      self->raw, &error))
          goto capture_failure;
        memcpy (self->trailer,
                plaintext->data + GOODIX55A2_PACKED_FRAME_SIZE,
                sizeof (self->trailer));
        fpi_ssm_mark_completed (ssm);
        break;

invalid_capture:
        g_set_error_literal (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                             "Invalid GF3206 capture reply count");
capture_failure:
        fpi_ssm_mark_failed (ssm, g_steal_pointer (&error));
        break;
      }

    default:
      g_assert_not_reached ();
    }
}

static void
start_capture (FpiSsm *parent)
{
  FpiSsm *child = fpi_ssm_new (fpi_ssm_get_device (parent),
                               capture_run_state, CAPTURE_NUM_STATES);

  fpi_ssm_start_subsm (parent, child);
}

static void
jump_to_capture_at_rate (FpiSsm *ssm,
                         gint    state)
{
  FpiDeviceGoodix55a2 *self =
    FPI_DEVICE_GOODIX55A2 (fpi_ssm_get_device (ssm));
  gint64 elapsed = g_get_monotonic_time () - self->last_capture_start;
  gint delay = MAX (0, GOODIX55A2_CAPTURE_INTERVAL_MS -
                       (gint) (elapsed / 1000));

  if (delay)
    fpi_ssm_jump_to_state_delayed (ssm, state, delay);
  else
    fpi_ssm_jump_to_state (ssm, state);
}

static GByteArray *
goodix55a2_build_nop_preamble (void)
{
  GByteArray *packet;
  guint8 buf[64] = { 0 };

  /* Outer command packet (type 0xa0) whose payload is the NOP command
   * packet with its inner checksum byte replaced by 0x88. */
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

static gboolean
goodix55a2_apply_otp_calibration (FpiDeviceGoodix55a2 *self,
                                  const guint8        *otp,
                                  gsize                otp_len,
                                  GError             **error)
{
  g_autoptr(GByteArray) config = g_byte_array_new ();
  GError *local_error = NULL;

  g_byte_array_append (config, chip_config, sizeof (chip_config));

  if (goodix_tls_config_apply_otp (config, otp, otp_len, &local_error))
    {
      gint tcode_offset = goodix_tls_config_find_entry (config, 4, 0x5c);
      gint fdt_offset = goodix_tls_config_find_entry (config, 2, 0x82);

      if (tcode_offset >= 0 && fdt_offset >= 0)
        fp_dbg ("GF3206 OTP calibration: tcode 0x%x, fdt delta 0x%x",
                FP_READ_UINT16_LE (config->data + tcode_offset),
                config->data[fdt_offset + 1]);
    }
  else if (local_error)
    {
      g_propagate_error (error, local_error);
      return FALSE;
    }
  else
    {
      fp_warn ("GF3206 OTP calibration missing or invalid, using default config");
    }

  goodix_tls_config_fix_checksum (config);
  g_clear_pointer (&self->config, g_byte_array_unref);
  self->config = g_steal_pointer (&config);
  return TRUE;
}

enum open_states
{
  OPEN_NOP_PREAMBLE,
  OPEN_FIRMWARE_SEND,
  OPEN_FIRMWARE_CHECK,
  OPEN_PMK_SEND,
  OPEN_PMK_CHECK,
  OPEN_RESET_SEND,
  OPEN_RESET_CHECK,
  OPEN_OTP_SEND,
  OPEN_OTP_CHECK,
  OPEN_TLS_PREPARE,
  OPEN_TLS_CONNECT_SEND,
  OPEN_TLS_CONNECT_PROCESS,
  OPEN_TLS_FINISH_PROCESS,
  OPEN_TLS_SETTLE,
  OPEN_CONFIG_SEND,
  OPEN_CONFIG_CHECK,
  OPEN_DRV_SEND,
  OPEN_DRV_CHECK,
  OPEN_FDT_SEND,
  OPEN_FDT_CHECK,
  OPEN_CALIBRATION_CAPTURE,
  OPEN_CALIBRATION_COLLECT,
  OPEN_CALIBRATION_BUILD,

  /* Consent-gated in-driver PSK recovery (appended so the normal open
   * sequence and its state numbering are unchanged). */
  OPEN_PSK_RESET_ID_SEND,
  OPEN_PSK_RESET_ID_CHECK,
  OPEN_PSK_RESET_BLOB_SEND,
  OPEN_PSK_RESET_BLOB_CHECK,

  OPEN_NUM_STATES,
};

static gboolean
check_firmware (FpiDeviceGoodix55a2 *self,
                GError             **error)
{
  const guint8 *payload;
  gsize payload_len;
  g_autofree char *firmware = NULL;
  g_autofree char *firmware_valid = NULL;

  if (!check_command_replies (self, 0xa8, 2, &payload, &payload_len, error))
    return FALSE;
  if (payload_len == 0)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR,
                           FP_DEVICE_ERROR_PROTO,
                           "GF3206 firmware response is empty");
      return FALSE;
    }

  firmware = g_strndup ((const char *) payload, payload_len);
  firmware_valid = g_utf8_make_valid (firmware, -1);
  if (payload_len == sizeof (expected_firmware) &&
      memcmp (payload, expected_firmware, sizeof (expected_firmware)) == 0)
    fp_dbg ("GF3206 firmware: %s", firmware_valid);
  else
    fp_warn ("Untested GF3206 firmware '%s'; continuing as the PoC does",
             firmware_valid);

  return TRUE;
}

static void
calibration_get_otp (FpiDeviceGoodix55a2 *self,
                     guint32             *tcode_out,
                     guint32             *fdt_out)
{
  guint32 tcode = 0;
  guint32 fdt = 0;

  if (self->config)
    {
      gint tcode_offset = goodix_tls_config_find_entry (self->config, 4, 0x5c);
      gint fdt_offset = goodix_tls_config_find_entry (self->config, 2, 0x82);

      if (tcode_offset >= 0 &&
          (gsize) tcode_offset + 2 <= self->config->len)
        tcode = FP_READ_UINT16_LE (self->config->data + tcode_offset);
      if (fdt_offset >= 0 &&
          (gsize) fdt_offset + 2 <= self->config->len)
        fdt = self->config->data[fdt_offset + 1];
    }

  *tcode_out = tcode;
  *fdt_out = fdt;
}

static void
calibration_make_params (FpiDeviceGoodix55a2     *self,
                         GoodixTlsCalCacheParams *params)
{
  guint32 tcode = 0, fdt = 0;

  calibration_get_otp (self, &tcode, &fdt);
  *params = (GoodixTlsCalCacheParams) {
    .path = GOODIX55A2_CAL_CACHE_PATH,
    .magic = GOODIX55A2_CAL_CACHE_MAGIC,
    .width = GOODIX55A2_IMAGE_WIDTH,
    .height = GOODIX55A2_IMAGE_HEIGHT,
    .crop_x = GOODIX55A2_STRIPE_CROP_X,
    .crop_y = GOODIX55A2_STRIPE_CROP_Y,
    .tag_a = tcode,
    .tag_b = fdt,
    .min_empty_mean = GOODIX55A2_CAL_MIN_EMPTY_MEAN,
    .max_empty_std = GOODIX55A2_CAL_MAX_EMPTY_STD,
  };
}

static gboolean
calibration_cache_load (FpiDeviceGoodix55a2 *self)
{
  GoodixTlsCalCacheParams params;
  g_autoptr(GError) load_error = NULL;

  calibration_make_params (self, &params);
  if (!goodix_tls_image_cal_cache_load (&params, self->baseline, &load_error))
    {
      if (load_error && !g_error_matches (load_error, G_FILE_ERROR, G_FILE_ERROR_NOENT))
        fp_dbg ("GF3206 ignoring calibration cache: %s", load_error->message);
      return FALSE;
    }

  for (guint i = 0; i < GOODIX55A2_IMAGE_PIXELS; i++)
    self->kr_q13[i] = GOODIX55A2_Q13_ONE;

  fp_dbg ("GF3206 loaded cached calibration from %s (tcode=0x%x fdt=0x%x)",
          params.path, params.tag_a, params.tag_b);
  return TRUE;
}

static void
calibration_cache_save (FpiDeviceGoodix55a2 *self)
{
  GoodixTlsCalCacheParams params;
  g_autoptr(GError) save_error = NULL;

  calibration_make_params (self, &params);
  if (!goodix_tls_image_cal_cache_save (&params, self->baseline, &save_error))
    {
      fp_dbg ("GF3206 could not save calibration cache %s: %s",
              params.path, save_error ? save_error->message : "unknown");
      return;
    }
  fp_dbg ("GF3206 saved calibration cache to %s (tcode=0x%x fdt=0x%x)",
          params.path, params.tag_a, params.tag_b);
}

static void
open_run_state (FpiSsm *ssm,
                FpDevice *device)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (device);
  g_autoptr(GError) error = NULL;

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case OPEN_NOP_PREAMBLE:
      {
        GByteArray *packet = goodix55a2_build_nop_preamble ();
        start_exchange (ssm, packet, 0);
      }
      break;

    case OPEN_FIRMWARE_SEND:
      start_command (ssm, 0xa8, firmware_payload, sizeof (firmware_payload), 2);
      break;

    case OPEN_FIRMWARE_CHECK:
      if (!check_firmware (self, &error))
        goto failure;
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_RESET_SEND:
      start_command (ssm, 0xa2, reset_payload, sizeof (reset_payload), 2);
      break;

    case OPEN_RESET_CHECK:
      if (!check_command_replies (self, 0xa2, 2, NULL, NULL, &error))
        goto failure;
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_OTP_SEND:
      start_command (ssm, 0xa6, zero_payload, sizeof (zero_payload), 2);
      break;

    case OPEN_OTP_CHECK:
      {
        const guint8 *otp_payload;
        gsize otp_len;

        if (!check_command_replies (self, 0xa6, 2,
                                    &otp_payload, &otp_len, &error))
          goto failure;
        if (!goodix55a2_apply_otp_calibration (self,
                                              otp_payload,
                                              otp_len,
                                              &error))
          goto failure;
      }
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_PMK_SEND:
      start_command (ssm, 0xe4, pmk_query_payload,
                     sizeof (pmk_query_payload), 2);
      break;

    case OPEN_PMK_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;
        gboolean psk_matches;
        g_autofree gchar *remedy = NULL;

        if (!check_command_replies (self, 0xe4, 2,
                                    &payload, &payload_len, &error))
          goto failure;

        /* The driver never rewrites the PSK on its own. On a mismatch it
         * fails closed unless the administrator has armed the explicit,
         * one-shot consent token (goodix55a2-psk-tool request-reset), in
         * which case the OPEN_PSK_RESET_* states perform the same preset
         * PSK write as the standalone tool and then re-query the hash. */
        psk_matches = goodix55a2_check_pmk_hash (payload, payload_len,
                                                 self->expected_pmk_hash,
                                                 &error);
        if (error)
          goto failure;
        if (!psk_matches)
          {
            if (self->psk_custom)
              {
                /* A zero-PSK reset cannot complete while a custom key file
                 * is selected: after zeroing the sensor the driver would
                 * still expect the custom hash. */
                remedy = g_strdup_printf (
                  "GF3206 sensor PSK does not match the key file; the "
                  "sensor may have been re-paired by Windows. To fix: "
                  "(1) keep Windows Hello - re-run the read-only recovery "
                  "at /usr/share/goodix55a2/recover_windows_psk.py and "
                  "update %s; or (2) switch to the Linux zero PSK - "
                  "remove/rename %s and unset %s, then run "
                  "\"sudo goodix55a2-psk-tool request-reset\" and retry "
                  "authentication (or stop fprintd and run "
                  "\"sudo goodix55a2-psk-tool reset-zero-psk\").",
                  GOODIX55A2_PSK_FILE_DEFAULT,
                  GOODIX55A2_PSK_FILE_DEFAULT,
                  GOODIX55A2_PSK_FILE_ENV);
                fp_warn ("%s", remedy);
                g_set_error (&error, FP_DEVICE_ERROR,
                             FP_DEVICE_ERROR_NOT_SUPPORTED, "%s", remedy);
                goto failure;
              }

            if (goodix55a2_reset_request_present ())
              {
                fp_warn ("GF3206 PSK mismatch with an armed reset request; "
                         "provisioning the all-zero PSK in-process. This "
                         "invalidates existing Windows Hello pairing.");
                /* Consume the token before any write so the action is
                 * strictly one-shot even if the reset sequence fails. */
                goodix55a2_reset_request_consume ();
                self->psk_reset_active = TRUE;
                fpi_ssm_jump_to_state (ssm, OPEN_PSK_RESET_ID_SEND);
                break;
              }

            remedy = g_strdup_printf (
              "GF3206 sensor PSK does not match the zero PSK this driver "
              "uses by default. To fix: (1) keep Windows Hello pairing - "
              "recover the Windows-paired PSK read-only with "
              "/usr/share/goodix55a2/recover_windows_psk.py and install it "
              "as %s (or set %s); or (2) Linux-only zero-PSK reset, which "
              "BREAKS Windows Hello - run "
              "\"sudo goodix55a2-psk-tool request-reset\" then retry "
              "fingerprint authentication so the driver repairs the sensor "
              "in place without stopping fprintd, or stop fprintd and run "
              "\"sudo goodix55a2-psk-tool reset-zero-psk\". Diagnostics: "
              "goodix55a2-psk-tool status/check; see journalctl -u fprintd.",
              GOODIX55A2_PSK_FILE_DEFAULT,
              GOODIX55A2_PSK_FILE_ENV);
            fp_warn ("%s", remedy);
            g_set_error (&error, FP_DEVICE_ERROR,
                         FP_DEVICE_ERROR_NOT_SUPPORTED, "%s", remedy);
            goto failure;
          }

        if (self->psk_reset_active)
          {
            fp_info ("GF3206 in-driver zero-PSK reset verified; "
                     "continuing device open");
            self->psk_reset_active = FALSE;
          }
        else if (goodix55a2_reset_request_present ())
          {
            /* The sensor already matches the selected key, so an armed
             * reset is unnecessary. Consume it here so a stale token can
             * never trigger an unexpected write on a later mismatch. */
            fp_info ("GF3206 PSK already matches; discarding unused "
                     "reset request");
            goodix55a2_reset_request_consume ();
          }
        fpi_ssm_next_state (ssm);
        break;
      }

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
                                 "Invalid GF3206 TLS connect reply count");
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
                                   "GF3206 TLS produced no server flight");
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
                                 "Invalid GF3206 TLS handshake reply count");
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
                                 "GF3206 TLS handshake did not complete");
            goto failure;
          }

        server_flight = goodix_tls_session_drain (self->tls_session,
                                                  &error);
        if (!server_flight || server_flight->len == 0)
          {
            if (!error)
              g_set_error_literal (&error, FP_DEVICE_ERROR,
                                   FP_DEVICE_ERROR_PROTO,
                                   "GF3206 TLS produced no final flight");
            goto failure;
          }
        packet = goodix_tls_build_tls (server_flight->data,
                                       server_flight->len);
        start_exchange (ssm, packet, 0);
        break;
      }

    case OPEN_TLS_SETTLE:
      /* The device needs a short settle window after receiving the final TLS
       * flight. Without it, the next image request is answered with a stale
       * 0xd0 response instead of a 0xb2 image packet. */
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

    case OPEN_FDT_SEND:
      start_command (ssm, 0x36, fdt_mode, sizeof (fdt_mode), 2);
      break;

    case OPEN_FDT_CHECK:
      if (!check_command_replies (self, 0x36, 2, NULL, NULL, &error))
        goto failure;
      if (!self->calibration_cached && calibration_cache_load (self))
        {
          self->calibration_cached = TRUE;
          self->calibration_target = GOODIX55A2_CALIBRATION_VALIDATE_FRAMES;
          self->calibration_index = 0;
        }
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_CALIBRATION_CAPTURE:
      start_capture (ssm);
      break;

    case OPEN_CALIBRATION_COLLECT:
      memcpy (self->calibration_frames +
              self->calibration_index * GOODIX55A2_IMAGE_PIXELS,
              self->raw,
              GOODIX55A2_IMAGE_PIXELS * sizeof (*self->raw));
      self->calibration_index++;
      if (self->calibration_index < self->calibration_target)
        jump_to_capture_at_rate (ssm, OPEN_CALIBRATION_CAPTURE);
      else
        fpi_ssm_next_state (ssm);
      break;

    case OPEN_CALIBRATION_BUILD:
      if (self->calibration_cached)
        {
          if (goodix55a2_calibration_is_stable (
                self->calibration_frames,
                GOODIX55A2_CALIBRATION_VALIDATE_FRAMES,
                self->baseline, GOODIX55A2_CALIBRATION_MAX_DEVIATION,
                &error))
            {
              fp_dbg ("GF3206 cached calibration validated");
            }
          else
            {
              /* Do not discard a valid empty-sensor baseline just because a
               * finger is resting on the sensor (e.g. power-button press)
               * during open. Keep the cached baseline and let scan_run_state
               * process the touch immediately. */
              fp_dbg ("GF3206 calibration validation deviated (%s); keeping "
                      "cached baseline (finger may be on sensor)",
                      error ? error->message : "unknown");
              g_clear_error (&error);
            }
          self->calibration_valid = TRUE;
          g_clear_pointer (&self->calibration_frames, g_free);
          fpi_ssm_mark_completed (ssm);
          break;
        }

      if (!goodix55a2_build_calibration (self->calibration_frames,
                                         GOODIX55A2_CALIBRATION_FRAMES,
                                         self->baseline, &error))
        goto failure;
      if (!goodix55a2_calibration_is_stable (
            self->calibration_frames, GOODIX55A2_CALIBRATION_FRAMES,
            self->baseline, GOODIX55A2_CALIBRATION_MAX_DEVIATION, &error))
        {
          if (self->calibration_attempts + 1 <
              GOODIX55A2_CALIBRATION_MAX_ATTEMPTS)
            {
              fp_warn ("GF3206 calibration unstable on attempt %u (%s); "
                       "retrying in %d ms",
                       self->calibration_attempts + 1,
                       error->message,
                       GOODIX55A2_CALIBRATION_RETRY_SETTLE_MS);
              g_clear_error (&error);
              self->calibration_attempts++;
              self->calibration_index = 0;
              fpi_ssm_jump_to_state_delayed (
                ssm, OPEN_CALIBRATION_CAPTURE,
                GOODIX55A2_CALIBRATION_RETRY_SETTLE_MS);
              break;
            }

          fp_warn ("GF3206 calibration failed after %u attempts",
                   self->calibration_attempts + 1);
          goto failure;
        }
      for (guint i = 0; i < GOODIX55A2_IMAGE_PIXELS; i++)
        self->kr_q13[i] = GOODIX55A2_Q13_ONE;
      self->calibration_cached = TRUE;
      self->calibration_valid = TRUE;
      calibration_cache_save (self);
      g_clear_pointer (&self->calibration_frames, g_free);
      fpi_ssm_mark_completed (ssm);
      break;

    case OPEN_PSK_RESET_ID_SEND:
      /* First preset-write (0xe0): the fixed PSK identity TLV. */
      start_command (ssm, 0xe0, psk_id_payload,
                     sizeof (psk_id_payload), 2);
      break;

    case OPEN_PSK_RESET_ID_CHECK:
      {
        const guint8 *reply = NULL;
        gsize reply_len = 0;

        if (!check_command_replies (self, 0xe0, 2, &reply, &reply_len,
                                    &error) ||
            reply_len < 1 || reply[0] != 0)
          {
            if (!error)
              g_set_error_literal (&error, FP_DEVICE_ERROR,
                                   FP_DEVICE_ERROR_PROTO,
                                   "GF3206 PSK identity write failed");
            goto failure;
          }
        fpi_ssm_next_state (ssm);
        break;
      }

    case OPEN_PSK_RESET_BLOB_SEND:
      {
        guint8 wb[GOODIX55A2_ZERO_PSK_WB_LEN];
        guint8 write_payload[sizeof (psk_write_prefix) +
                            GOODIX55A2_ZERO_PSK_WB_LEN];

        if (strlen (zero_psk_wb_hex) !=
            GOODIX55A2_ZERO_PSK_WB_LEN * 2)
          {
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_PROTO,
                                 "GF3206 internal error: bad zero-PSK blob");
            goto failure;
          }

        for (guint i = 0; i < GOODIX55A2_ZERO_PSK_WB_LEN; i++)
          {
            gint hi = g_ascii_xdigit_value (zero_psk_wb_hex[2 * i]);
            gint lo = g_ascii_xdigit_value (zero_psk_wb_hex[2 * i + 1]);
            if (hi < 0 || lo < 0)
              {
                g_set_error_literal (&error, FP_DEVICE_ERROR,
                                     FP_DEVICE_ERROR_PROTO,
                                     "GF3206 internal error: invalid "
                                     "zero-PSK blob hex");
                goto failure;
              }
            wb[i] = (guint8) ((hi << 4) | lo);
          }

        memcpy (write_payload, psk_write_prefix,
                sizeof (psk_write_prefix));
        memcpy (write_payload + sizeof (psk_write_prefix), wb,
                sizeof (wb));
        start_command (ssm, 0xe0, write_payload,
                       sizeof (write_payload), 2);
        break;
      }

    case OPEN_PSK_RESET_BLOB_CHECK:
      {
        const guint8 *reply = NULL;
        gsize reply_len = 0;

        if (!check_command_replies (self, 0xe0, 2, &reply, &reply_len,
                                    &error) ||
            reply_len < 1 || reply[0] != 0)
          {
            if (!error)
              g_set_error_literal (&error, FP_DEVICE_ERROR,
                                   FP_DEVICE_ERROR_PROTO,
                                   "GF3206 zero-PSK write failed");
            goto failure;
          }

        /* Re-run the 0xe4 PMK hash query; OPEN_PMK_CHECK verifies the new
         * hash against the selected (zero) key and continues the normal
         * open sequence. */
        fpi_ssm_jump_to_state (ssm, OPEN_PMK_SEND);
        break;
      }

    default:
      g_assert_not_reached ();
    }
  return;

failure:
  fpi_ssm_mark_failed (ssm, g_steal_pointer (&error));
}

static gboolean
reset_usb_port (FpiDeviceGoodix55a2 *self,
                GError             **error)
{
  GUsbDevice *usb = fpi_device_get_usb_device (FP_DEVICE (self));
  GError *reset_error = NULL;

  release_interface (self, NULL);
  if (!g_usb_device_reset (usb, &reset_error))
    {
      g_propagate_error (error, reset_error);
      return FALSE;
    }
  return TRUE;
}

static void
reset_usb_and_reopen (FpiDeviceGoodix55a2 *self,
                      GError              *error)
{
  GError *reset_error = NULL;

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  explicit_bzero (self->tls_psk, sizeof (self->tls_psk));
  explicit_bzero (self->expected_pmk_hash,
                  sizeof (self->expected_pmk_hash));
  self->psk_reset_active = FALSE;
  self->calibration_valid = FALSE;
  self->calibration_cached = FALSE;
  self->calibration_index = 0;
  self->calibration_attempts = 0;
  g_byte_array_set_size (self->rx_buffer, 0);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  clear_swipe_frames (self);

  if (!reset_usb_port (self, &reset_error))
    {
      g_warning ("GF3206 USB reset failed: %s", reset_error->message);
      g_clear_error (&reset_error);
    }

  /* dev_open() is the only entry point that performs PSK selection and
   * interface claiming. It re-enters through the same path used for a
   * first open, so recovery preserves PSK/custom-key handling. */
  dev_open (FP_IMAGE_DEVICE (self));
  g_clear_error (&error);
}

static void
run_scan_recovery_after_deactivate (FpiDeviceGoodix55a2 *self)
{
  /* Called only after fpi_image_device_deactivate_complete() has made
   * the device inactive. A fresh dev_open() is therefore legal here. */
  g_clear_object (&self->io_cancellable);
  self->led_active = FALSE;
  self->led_started = FALSE;
  self->led_sending = FALSE;
  self->led_last_toggle = 0;
  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  explicit_bzero (self->tls_psk, sizeof (self->tls_psk));
  explicit_bzero (self->expected_pmk_hash,
                  sizeof (self->expected_pmk_hash));
  self->psk_reset_active = FALSE;
  self->calibration_valid = FALSE;
  self->calibration_cached = FALSE;
  self->calibration_index = 0;
  self->calibration_attempts = 0;
  g_byte_array_set_size (self->rx_buffer, 0);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  clear_swipe_frames (self);

  if (!reset_usb_port (self, NULL))
    fp_warn ("GF3206 USB reset during scan recovery failed");

  dev_open (FP_IMAGE_DEVICE (self));
}

static void
reset_usb_and_reopen_scan (FpiDeviceGoodix55a2 *self,
                           GError              *error)
{
  /* A mid-scan USB failure invalidates the active TLS session and
   * calibration. Report a retry and deactivate first; led_clear_complete
   * runs the recovery only after deactivation has completed. */
  self->scan_recovery_attempts++;
  self->scan_recovery_pending = TRUE;
  fp_warn ("GF3206 transient USB error during scan (%s); resetting port "
           "and re-opening (attempt %u of %u)",
           error->message, self->scan_recovery_attempts,
           GOODIX55A2_SCAN_RECOVERY_MAX_ATTEMPTS);

  fpi_image_device_retry_scan (FP_IMAGE_DEVICE (self),
                               FP_DEVICE_RETRY_GENERAL);
  g_clear_error (&error);
}

static void
release_interface (FpiDeviceGoodix55a2 *self,
                   GError             **error)
{
  if (!self->claimed)
    return;

  g_usb_device_release_interface (fpi_device_get_usb_device (FP_DEVICE (self)),
                                  self->interface_number, 0, error);
  self->claimed = FALSE;
}

static void
open_complete (FpiSsm *ssm,
               FpDevice *device,
               GError *error)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (device);

  g_clear_pointer (&self->calibration_frames, g_free);
  if (error)
    {
      if (goodix55a2_error_is_recoverable_usb (error) &&
          self->open_recovery_attempts <
            GOODIX55A2_OPEN_RECOVERY_MAX_ATTEMPTS)
        {
          self->open_recovery_attempts++;
          fp_warn ("GF3206 transient USB error (%s); resetting port and "
                   "retrying open (attempt %u of %u)",
                   error->message, self->open_recovery_attempts,
                   GOODIX55A2_OPEN_RECOVERY_MAX_ATTEMPTS);
          reset_usb_and_reopen (self, error);
          return;
        }

      self->psk_reset_active = FALSE;
      g_clear_pointer (&self->tls_session, goodix_tls_session_free);
      release_interface (self, NULL);
    }
    else
      {
        self->open_recovery_attempts = 0;
        self->scan_recovery_attempts = 0;
        self->scan_recovery_pending = FALSE;
      }

    fpi_image_device_open_complete (FP_IMAGE_DEVICE (self), error);
}

static gboolean
claim_and_validate_interface (FpiDeviceGoodix55a2 *self,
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

      if (g_usb_interface_get_alternate (interface) != 0 ||
          g_usb_interface_get_class (interface) !=
            G_USB_DEVICE_CLASS_VENDOR_SPECIFIC)
        continue;

      endpoints = g_usb_interface_get_endpoints (interface);
      addresses = g_new (guint8, endpoints->len);

      /* GUsb exposes bDescriptorType through get_kind(), not bmAttributes.
       * The GF3206 vendor interface contains only its bulk endpoint pair. */
      for (guint endpoint_index = 0;
           endpoint_index < endpoints->len;
           endpoint_index++)
        {
          GUsbEndpoint *endpoint = g_ptr_array_index (endpoints,
                                                      endpoint_index);

          addresses[endpoint_index] = g_usb_endpoint_get_address (endpoint);
          fp_dbg ("GF3206 endpoint 0x%02x, max packet size %u",
                  addresses[endpoint_index],
                  g_usb_endpoint_get_maximum_packet_size (endpoint));
        }

      if (!goodix55a2_select_bulk_endpoints (addresses, endpoints->len,
                                             &bulk_in, &bulk_out, NULL))
        continue;

      interface_number = g_usb_interface_get_number (interface);
      found = TRUE;
      break;
    }
  if (!found)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_NOT_SUPPORTED,
                           "GF3206 USB interface or bulk endpoints are missing");
      return FALSE;
    }

  if (!g_usb_device_claim_interface (usb, interface_number, 0, error))
    return FALSE;
  self->interface_number = interface_number;
  self->bulk_in = bulk_in;
  self->bulk_out = bulk_out;
  self->claimed = TRUE;
  fp_dbg ("GF3206 using interface %u, bulk OUT 0x%02x, bulk IN 0x%02x",
          self->interface_number, self->bulk_out, self->bulk_in);
  return TRUE;
}

static void
dev_open (FpImageDevice *device)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (device);
  g_autoptr(GError) error = NULL;
  const char *psk_file_env;
  gboolean explicit_psk_file;
  FpiSsm *ssm;

  psk_file_env = g_getenv (GOODIX55A2_PSK_FILE_ENV);
  explicit_psk_file = psk_file_env != NULL && *psk_file_env != '\0';
  if (!goodix55a2_psk_select (explicit_psk_file ? psk_file_env :
                                                  GOODIX55A2_PSK_FILE_DEFAULT,
                              explicit_psk_file,
                              self->tls_psk, self->expected_pmk_hash,
                              &self->psk_custom, &error))
    {
      fpi_image_device_open_complete (device,
                                      g_steal_pointer (&error));
      return;
    }

  if (!claim_and_validate_interface (self, &error))
    {
      fpi_image_device_open_complete (device, g_steal_pointer (&error));
      return;
    }

  g_clear_object (&self->io_cancellable);
  g_byte_array_set_size (self->rx_buffer, 0);
  self->led_available = TRUE;
  self->led_active = FALSE;
  self->led_started = FALSE;
  self->led_orange = FALSE;
  self->led_target_orange = FALSE;
  self->led_sending = FALSE;
  self->led_last_toggle = 0;
  self->calibration_valid = FALSE;
  self->calibration_index = 0;
  self->calibration_attempts = 0;
  self->calibration_target = self->calibration_cached ?
                             GOODIX55A2_CALIBRATION_VALIDATE_FRAMES :
                             GOODIX55A2_CALIBRATION_FRAMES;
  g_clear_pointer (&self->calibration_frames, g_free);
  self->calibration_frames = g_new (guint16,
                                    self->calibration_target *
                                    GOODIX55A2_IMAGE_PIXELS);

  ssm = fpi_ssm_new (FP_DEVICE (self), open_run_state, OPEN_NUM_STATES);
  fpi_ssm_start (ssm, open_complete);
}

static void
dev_close (FpImageDevice *device)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (device);
  GError *error = NULL;

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  explicit_bzero (self->tls_psk, sizeof (self->tls_psk));
  g_clear_object (&self->io_cancellable);
  g_byte_array_set_size (self->rx_buffer, 0);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  g_slist_free_full (self->swipe_frames, g_free);
  self->swipe_frames = NULL;
  self->swipe_frame_count = 0;
  self->led_active = FALSE;
  self->led_started = FALSE;
  self->led_sending = FALSE;
  self->calibration_valid = FALSE;
  release_interface (self, &error);
  fpi_image_device_close_complete (device, error);
}

static void
clear_swipe_frames (FpiDeviceGoodix55a2 *self)
{
  g_slist_free_full (self->swipe_frames, g_free);
  self->swipe_frames = NULL;
  self->swipe_frame_count = 0;
  self->swipe_raw_count = 0;
  self->have_last_stripe = FALSE;
#if defined(HAVE_GOODIX_ENCLAVE) || defined(GOODIX55A2_USE_TOUCH)
  self->touch_have_best = FALSE;
  self->touch_best_nfeats = 0;
  self->touch_best_score = G_MININT;
#ifdef GOODIX55A2_USE_TOUCH
  g_clear_pointer (&self->touch_best_probe, goodix_touch_probe_free);
#endif
#endif /* HAVE_GOODIX_ENCLAVE || GOODIX55A2_USE_TOUCH */
}

#if !defined(HAVE_GOODIX_ENCLAVE) && !defined(GOODIX55A2_USE_TOUCH)
static void
append_swipe_frame (FpiDeviceGoodix55a2 *self)
{
  g_autofree guint8 *full = g_malloc (GOODIX55A2_IMAGE_PIXELS);
  struct fpi_frame *frame;
  guint mad;

  goodix55a2_normalize (self->corrected, full);

  frame = g_malloc0 (sizeof (*frame) + GOODIX55A2_STRIPE_PIXELS);
  goodix55a2_crop_stripe (full, frame->data);
  goodix55a2_stripe_contrast (frame->data);

  /* Keep only stripes covering new finger area; near-duplicate frames from a
   * slow swipe would otherwise stack as motion smear. */
  mad = self->have_last_stripe ?
        goodix55a2_stripe_mad (frame->data, self->last_stripe) : G_MAXUINT;
  if (self->have_last_stripe && mad < GOODIX55A2_STRIPE_KEEP_MAD)
    {
      g_free (frame);
      return;
    }

#ifdef GOODIX55A2_NN_GATE
  /* Experimental veto only: a stripe the MAD rule kept may still be
   * dropped by the gate. It never resurrects a MAD-rejected stripe. */
  {
    GoodixTlsNNGateFeatures feats;
    goodix_tls_nngate_features_keep (frame->data,
                                     self->have_last_stripe ?
                                       self->last_stripe : NULL,
                                     GOODIX55A2_STRIPE_WIDTH,
                                     GOODIX55A2_STRIPE_HEIGHT, &feats);
    if (!goodix_tls_nngate_predict (&GOODIX_TLS_NNGATE_KEEP_MODEL, &feats))
      {
        g_free (frame);
        return;
      }
  }
#endif

  memcpy (self->last_stripe, frame->data, GOODIX55A2_STRIPE_PIXELS);
  self->have_last_stripe = TRUE;
  self->swipe_frames = g_slist_prepend (self->swipe_frames, frame);
  self->swipe_frame_count++;
}
#endif /* !HAVE_GOODIX_ENCLAVE */

static void
goodix55a2_debug_dump_image (FpImage *image)
{
  static guint dump_index = 0;
  const gchar *dir = g_getenv ("GOODIX55A2_DUMP_DIR");
  g_autoptr(GByteArray) buf = NULL;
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
  buf = g_byte_array_new ();
  g_byte_array_append (buf, (const guint8 *) header, header_len);
  g_byte_array_append (buf, data, data_len);

#if defined(HAVE_GOODIX_ENCLAVE) || defined(GOODIX55A2_USE_TOUCH)
  path = g_strdup_printf ("%s/touch_%02u.pgm", dir, dump_index++);
#else
  path = g_strdup_printf ("%s/swipe_%02u.pgm", dir, dump_index++);
#endif
  if (g_file_set_contents (path, (const gchar *) buf->data, buf->len, NULL))
    fp_dbg ("GF3206 dumped image to %s", path);
}

#ifdef HAVE_GOODIX_ENCLAVE
/*
 * Windows-style touch capture for the enclave matcher: capture a single
 * flat-fielded, normalized, cropped 168x48 frame per tap. Strong frames
 * submit immediately; marginal/partial initial touch-down frames sample up
 * to GOODIX55A2_TOUCH_BEST_WINDOW frames and submit the highest-scoring one.
 * Enrollment builds a multi-subtemplate gallery across distinct placements
 * and edges of the finger (requiring lift-and-tap via AWAIT_FINGER_OFF).
 */
static void
emit_touch_best (FpiDeviceGoodix55a2 *self)
{
  g_autoptr(FpImage) image = NULL;
  GoodixEnclaveProbe *probe = NULL;
  GoodixEnclaveTemplate *tpl = NULL;
  GBytes *packed = NULL;

  probe = goodix_enclave_probe_new ();
  probe->count = self->touch_best_nfeats;
  memcpy (probe->feats, self->touch_best_feats,
          self->touch_best_nfeats * sizeof (*self->touch_best_feats));
  tpl = goodix_enclave_template_from_features (self->touch_best_feats,
                                               self->touch_best_nfeats);
  packed = goodix_enclave_template_pack (tpl, NULL);
  goodix_enclave_template_free (tpl);
  if (packed)
    {
      gsize plen = g_bytes_get_size (packed);
      probe->packed_template = g_malloc (plen);
      memcpy (probe->packed_template, g_bytes_get_data (packed, NULL), plen);
      probe->packed_len = plen;
      g_bytes_unref (packed);
    }

  fp_dbg ("GF3206 enclave extracted %u features from %ux%u touch (score %d)",
          self->touch_best_nfeats, GOODIX55A2_STRIPE_WIDTH,
          GOODIX55A2_STRIPE_HEIGHT, self->touch_best_score);

  image = fp_image_new (GOODIX55A2_STRIPE_WIDTH, GOODIX55A2_STRIPE_HEIGHT);
  memcpy (image->data, self->touch_best_stripe, GOODIX55A2_STRIPE_PIXELS);
  fp_image_set_enclave_probe (image, probe);
  goodix55a2_debug_dump_image (image);
  image->ppmm = GOODIX55A2_PPMM;
  image->flags |= FPI_IMAGE_PARTIAL;
  fpi_image_device_image_captured (FP_IMAGE_DEVICE (self),
                                   g_steal_pointer (&image));
}

static gboolean
submit_touch_frame (FpiDeviceGoodix55a2 *self)
{
  g_autofree guint8 *full = g_malloc (GOODIX55A2_IMAGE_PIXELS);
  g_autofree guint8 *stripe = g_malloc (GOODIX55A2_STRIPE_PIXELS);
  g_autofree guint16 *raw12 = g_new (guint16, GOODIX55A2_STRIPE_PIXELS);
  GoodixEnclaveFeature feats[GOODIX_ENCLAVE_MAX_FEATURES];
  guint nfeats = 0;
  g_autoptr(GError) probe_error = NULL;
  guint64 sum = 0;
  guint sat0 = 0;
  gdouble mean;
  guint sat0_pct;
  gint score;
  gboolean strong;
  gboolean ok;

  goodix55a2_normalize (self->corrected, full);
  goodix55a2_crop_stripe (full, stripe);
  goodix55a2_stripe_contrast (stripe);

  for (gsize i = 0; i < GOODIX55A2_STRIPE_PIXELS; i++)
    {
      guint8 v = stripe[i];
      sum += v;
      if (v == 0)
        sat0++;
      raw12[i] = (guint16) v << 4;
    }
  mean = (gdouble) sum / (gdouble) GOODIX55A2_STRIPE_PIXELS;
  sat0_pct = (sat0 * 100u) / GOODIX55A2_STRIPE_PIXELS;

  ok = goodix_enclave_extract_features (raw12, GOODIX55A2_STRIPE_WIDTH,
                                        GOODIX55A2_STRIPE_HEIGHT,
                                        feats, &nfeats, &probe_error);
  if (!ok || nfeats < GOODIX55A2_TOUCH_MIN_FEATURES)
    {
      if (probe_error)
        fp_dbg ("GF3206 enclave touch extract failed: %s", probe_error->message);
      else
        fp_dbg ("GF3206 enclave touch too few features (%u < %u); waiting",
                nfeats, GOODIX55A2_TOUCH_MIN_FEATURES);
      return FALSE;
    }

  /* Strongly prefer more features, then lower black-clipping, then exposure. */
  score = (gint) nfeats * 100 - (gint) sat0_pct * 80 +
          MIN ((gint) mean, 150) / 2;
  if (!self->touch_have_best || score > self->touch_best_score)
    {
      self->touch_have_best = TRUE;
      memcpy (self->touch_best_stripe, stripe, GOODIX55A2_STRIPE_PIXELS);
      memcpy (self->touch_best_feats, feats, nfeats * sizeof (*feats));
      self->touch_best_nfeats = nfeats;
      self->touch_best_score = score;
    }

  strong = (nfeats >= GOODIX55A2_TOUCH_GOOD_FEATURES &&
            mean >= GOODIX55A2_TOUCH_GOOD_MEAN &&
            sat0_pct <= GOODIX55A2_TOUCH_MAX_SAT0_PCT);
  if (!strong && self->swipe_raw_count < GOODIX55A2_TOUCH_BEST_WINDOW)
    {
      fp_dbg ("GF3206 enclave marginal touch (feats=%u mean=%.1f sat0=%u%% "
              "score=%d); sampling %u/%u",
              nfeats, mean, sat0_pct, score,
              self->swipe_raw_count, GOODIX55A2_TOUCH_BEST_WINDOW);
      return FALSE;
    }

  emit_touch_best (self);
  return TRUE;
}
#elif defined(GOODIX55A2_USE_TOUCH)
static void
emit_touch_best (FpiDeviceGoodix55a2 *self)
{
  g_autoptr(FpImage) image = NULL;
  g_autoptr(GBytes) packed = NULL;
  g_autoptr(GError) err = NULL;
  GoodixTouchOptions opts = goodix_touch_default_options ();

  if (!self->touch_best_probe)
    return;
  if (self->deactivating)
    {
      g_clear_pointer (&self->touch_best_probe, goodix_touch_probe_free);
      return;
    }
  packed = goodix_touch_probe_pack (&GOODIX_TOUCH_PROFILE_55A2, &opts,
                                    self->touch_best_probe, &err);
  g_clear_pointer (&self->touch_best_probe, goodix_touch_probe_free);
  if (!packed)
    {
      fp_warn ("GF3206 goodix-touch pack failed: %s",
               err ? err->message : "unknown");
      if (!self->deactivating)
        fpi_image_device_retry_scan (FP_IMAGE_DEVICE (self),
                                     FP_DEVICE_RETRY_CENTER_FINGER);
      return;
    }

  fp_dbg ("GF3206 goodix-touch extracted %u features from %ux%u touch (score %d)",
          self->touch_best_nfeats, GOODIX55A2_STRIPE_WIDTH,
          GOODIX55A2_STRIPE_HEIGHT, self->touch_best_score);

  image = fp_image_new (GOODIX55A2_STRIPE_WIDTH, GOODIX55A2_STRIPE_HEIGHT);
  memcpy (image->data, self->touch_best_stripe, GOODIX55A2_STRIPE_PIXELS);
  fp_image_set_touch_probe (image, packed);
  goodix55a2_debug_dump_image (image);
  image->ppmm = GOODIX55A2_PPMM;
  image->flags |= FPI_IMAGE_PARTIAL;
  fpi_image_device_image_captured (FP_IMAGE_DEVICE (self),
                                   g_steal_pointer (&image));
}

static gboolean
submit_touch_frame (FpiDeviceGoodix55a2 *self)
{
  g_autofree guint8 *full = g_malloc (GOODIX55A2_IMAGE_PIXELS);
  g_autofree guint8 *stripe = g_malloc (GOODIX55A2_STRIPE_PIXELS);
  GoodixTouchOptions opts = goodix_touch_default_options ();
  g_autoptr(GoodixTouchProbe) probe = NULL;
  g_autoptr(GError) probe_error = NULL;
  guint64 sum = 0;
  guint sat0 = 0;
  guint nfeats;
  gdouble mean;
  guint sat0_pct;
  gint score;
  gboolean strong;

  goodix55a2_normalize (self->corrected, full);
  goodix55a2_crop_stripe (full, stripe);
  goodix55a2_stripe_contrast (stripe);

  for (gsize i = 0; i < GOODIX55A2_STRIPE_PIXELS; i++)
    {
      guint8 v = stripe[i];
      sum += v;
      if (v == 0)
        sat0++;
    }
  mean = (gdouble) sum / (gdouble) GOODIX55A2_STRIPE_PIXELS;
  sat0_pct = (sat0 * 100u) / GOODIX55A2_STRIPE_PIXELS;

  probe = goodix_touch_extract_probe_u8 (&GOODIX_TOUCH_PROFILE_55A2, &opts,
                                         stripe, &probe_error);
  nfeats = goodix_touch_probe_feature_count (probe);
  if (!probe || nfeats < GOODIX55A2_TOUCH_MIN_FEATURES)
    {
      if (probe_error)
        fp_dbg ("GF3206 goodix-touch extract failed: %s", probe_error->message);
      else
        fp_dbg ("GF3206 goodix-touch too few features (%u < %u); waiting",
                nfeats, GOODIX55A2_TOUCH_MIN_FEATURES);
      return FALSE;
    }

  score = (gint) nfeats * 100 - (gint) sat0_pct * 80 +
          MIN ((gint) mean, 150) / 2;
  if (!self->touch_have_best || score > self->touch_best_score)
    {
      self->touch_have_best = TRUE;
      memcpy (self->touch_best_stripe, stripe, GOODIX55A2_STRIPE_PIXELS);
      g_clear_pointer (&self->touch_best_probe, goodix_touch_probe_free);
      self->touch_best_probe = g_steal_pointer (&probe);
      self->touch_best_nfeats = nfeats;
      self->touch_best_score = score;
    }

  strong = (nfeats >= GOODIX55A2_TOUCH_GOOD_FEATURES &&
            mean >= GOODIX55A2_TOUCH_GOOD_MEAN &&
            sat0_pct <= GOODIX55A2_TOUCH_MAX_SAT0_PCT);
  if (!strong && self->swipe_raw_count < GOODIX55A2_TOUCH_BEST_WINDOW)
    {
      fp_dbg ("GF3206 goodix-touch marginal touch (feats=%u mean=%.1f sat0=%u%% "
              "score=%d); sampling %u/%u",
              nfeats, mean, sat0_pct, score,
              self->swipe_raw_count, GOODIX55A2_TOUCH_BEST_WINDOW);
      return FALSE;
    }

  emit_touch_best (self);
  return TRUE;
}
#else
static void
submit_swipe (FpiDeviceGoodix55a2 *self)
{
  g_autoptr(FpImage) image = NULL;
  guint frame_count = self->swipe_frame_count;

  if (frame_count >= GOODIX55A2_SWIPE_MIN_STRIPES)
    {
      self->swipe_frames = g_slist_reverse (self->swipe_frames);
      image = goodix55a2_assemble_swipe (self->swipe_frames);
    }

  clear_swipe_frames (self);
  if (!image)
    {
      fp_dbg ("GF3206 swipe too short (%u distinct stripes; need %u)",
              frame_count, GOODIX55A2_SWIPE_MIN_STRIPES);
      fpi_image_device_retry_scan (FP_IMAGE_DEVICE (self),
                                   FP_DEVICE_RETRY_TOO_SHORT);
      return;
    }

  fp_dbg ("GF3206 assembled %u frames into %ux%u",
          frame_count, image->width, image->height);
  goodix55a2_debug_dump_image (image);
  image->ppmm = GOODIX55A2_PPMM;
  image->flags |= FPI_IMAGE_PARTIAL;
  fpi_image_device_image_captured (FP_IMAGE_DEVICE (self),
                                   g_steal_pointer (&image));
}
#endif /* HAVE_GOODIX_ENCLAVE */

enum scan_states
{
  SCAN_CAPTURE,
  SCAN_PROCESS,
  SCAN_LED_SET,
  SCAN_LED_SET_CHECK,
  SCAN_NUM_STATES,
};

static gboolean
scan_led_update_due (FpiDeviceGoodix55a2 *self)
{
  if (!self->led_available || !self->led_active)
    return FALSE;
  if (self->led_sending)
    return FALSE;
  /* The firmware runs the triple-blink-then-solid-orange pattern itself from a
   * single 00 00 32 command, so it is sent exactly once per session. */
  return !self->led_started;
}

static void
scan_run_state (FpiSsm *ssm,
                FpDevice *device)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (device);
  gint state = fpi_ssm_get_cur_state (ssm);

  self->scan_delayed = FALSE;
  if (self->deactivating &&
      (state == SCAN_CAPTURE || state == SCAN_PROCESS))
    {
      fpi_ssm_mark_completed (ssm);
      return;
    }

  switch (state)
    {
    case SCAN_CAPTURE:
      if (scan_led_update_due (self))
        {
          fpi_ssm_jump_to_state (ssm, SCAN_LED_SET);
          break;
        }
      start_capture (ssm);
      break;

    case SCAN_PROCESS:
      {
        gdouble mean;
        gdouble active_fraction;

        goodix55a2_flat_field (self->raw, self->baseline, self->kr_q13,
                               self->corrected);
        goodix55a2_finger_metrics (self->corrected, &mean,
                                   &active_fraction);
        fp_dbg ("GF3206 finger metrics: mean %.2f active %.3f",
                mean, active_fraction);

        if (self->state == FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_ON)
          {
            gboolean present = mean >= GOODIX55A2_FINGER_ON_MEAN &&
                               active_fraction >=
                                 GOODIX55A2_FINGER_ON_FRACTION;
#ifdef GOODIX55A2_NN_GATE
            /* Experimental veto only: the gate can turn a scalar
             * "present" into absent, never the reverse. The scalar
             * thresholds above stay authoritative. */
            if (present)
              {
                g_autofree guint8 *full = g_malloc (GOODIX55A2_IMAGE_PIXELS);
                g_autofree guint8 *stripe = g_malloc (GOODIX55A2_STRIPE_PIXELS);
                GoodixTlsNNGateFeatures feats;

                goodix55a2_normalize (self->corrected, full);
                goodix55a2_crop_stripe (full, stripe);
                goodix_tls_nngate_features_presence (
                  stripe, GOODIX55A2_STRIPE_WIDTH, GOODIX55A2_STRIPE_HEIGHT,
                  &feats);
                present = goodix_tls_nngate_predict (
                    &GOODIX_TLS_NNGATE_PRESENCE_MODEL, &feats);
              }
#endif

            self->finger_on_count = present ? self->finger_on_count + 1 : 0;
            if (self->finger_on_count >= GOODIX55A2_FINGER_ON_FRAMES)
              {
                clear_swipe_frames (self);
                self->finger_off_count = 0;
                fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self),
                                                       TRUE);
              }
          }

        if (self->state == FPI_IMAGE_DEVICE_STATE_CAPTURE)
          {
            gboolean absent = mean <= GOODIX55A2_FINGER_OFF_MEAN ||
                              active_fraction <=
                                GOODIX55A2_FINGER_OFF_FRACTION;

            self->finger_off_count = absent ? self->finger_off_count + 1 : 0;
#if defined(HAVE_GOODIX_ENCLAVE) || defined(GOODIX55A2_USE_TOUCH)
            if (!absent)
              {
                self->swipe_raw_count++;
                if (submit_touch_frame (self))
                  {
                    clear_swipe_frames (self);
                    fpi_ssm_mark_completed (ssm);
                    return;
                  }
                if (self->swipe_raw_count >= GOODIX55A2_TOUCH_MAX_FRAMES)
                  {
                    if (self->touch_have_best)
                      emit_touch_best (self);
                    else if (!self->deactivating)
                      fpi_image_device_retry_scan (
                        FP_IMAGE_DEVICE (self),
                        FP_DEVICE_RETRY_CENTER_FINGER);
                    clear_swipe_frames (self);
                    fpi_ssm_mark_completed (ssm);
                    return;
                  }
              }
            else if (self->finger_off_count >= GOODIX55A2_FINGER_OFF_FRAMES)
              {
                if (self->touch_have_best)
                  emit_touch_best (self);
                else if (!self->deactivating)
                  fpi_image_device_retry_scan (FP_IMAGE_DEVICE (self),
                                               FP_DEVICE_RETRY_CENTER_FINGER);
                clear_swipe_frames (self);
                fpi_ssm_mark_completed (ssm);
                return;
              }
#else
            if (!absent)
              {
                self->swipe_raw_count++;
                append_swipe_frame (self);
              }

            if (self->finger_off_count >= GOODIX55A2_FINGER_OFF_FRAMES)
              {
                submit_swipe (self);
                if (self->state == FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_OFF)
                  fpi_image_device_report_finger_status (
                    FP_IMAGE_DEVICE (self), FALSE);
                fpi_ssm_mark_completed (ssm);
                return;
              }

            if (self->swipe_frame_count >= GOODIX55A2_SWIPE_MAX_STRIPES ||
                self->swipe_raw_count >= GOODIX55A2_SWIPE_MAX_FRAMES)
              {
                /* Safety cap for an unusually long/slow swipe. Submit the
                 * assembled image and end this scan just like finger-off;
                 * otherwise we would keep capturing the same gesture and
                 * submit a second image when the finger finally lifts,
                 * which races action teardown and produces the
                 * "deactivating while not idle" / VerifyStop timeout. */
                submit_swipe (self);
                fpi_ssm_mark_completed (ssm);
                return;
              }
#endif /* HAVE_GOODIX_ENCLAVE */
          }

        if (self->state == FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_OFF)
          {
            gboolean absent = mean <= GOODIX55A2_FINGER_OFF_MEAN ||
                              active_fraction <=
                                GOODIX55A2_FINGER_OFF_FRACTION;

            self->finger_off_count = absent ? self->finger_off_count + 1 : 0;
            if (self->finger_off_count >= GOODIX55A2_FINGER_OFF_FRAMES)
              {
                fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self),
                                                       FALSE);
                fpi_ssm_mark_completed (ssm);
                return;
              }
          }

        if (self->deactivating ||
            self->state == FPI_IMAGE_DEVICE_STATE_IDLE ||
            self->state == FPI_IMAGE_DEVICE_STATE_INACTIVE)
          fpi_ssm_mark_completed (ssm);
        else
          {
            self->scan_delayed = TRUE;
            jump_to_capture_at_rate (ssm, SCAN_CAPTURE);
          }
        break;
      }

    case SCAN_LED_SET:
      /* One-shot firmware pattern: 3 orange blinks then solid orange. */
      self->led_target_orange = TRUE;
      self->led_sending = TRUE;
      start_command (ssm, 0xae, led_pattern_payload,
                     sizeof (led_pattern_payload), 2);
      break;

    case SCAN_LED_SET_CHECK:
      {
        g_autoptr(GError) led_error = NULL;

        self->led_sending = FALSE;
        if (check_command_replies (self, 0xae, 2, NULL, NULL,
                                   &led_error))
          {
            self->led_started = TRUE;
            self->led_orange = self->led_target_orange;
            self->led_last_toggle = g_get_monotonic_time ();
            fp_dbg ("GF3206 LED set to %s",
                    self->led_orange ? "orange" : "white");
          }
        else
          {
            fp_warn ("GF3206 LED command failed (%s); disabling LED control",
                     led_error->message);
            self->led_available = FALSE;
          }

        if (self->deactivating)
          fpi_ssm_mark_completed (ssm);
        else
          jump_to_capture_at_rate (ssm, SCAN_CAPTURE);
        break;
      }

    default:
      g_assert_not_reached ();
    }
}

static void start_scan (FpiDeviceGoodix55a2 *self);

enum led_clear_states
{
  LED_CLEAR_SEND,
  LED_CLEAR_CHECK,
  LED_CLEAR_NUM_STATES,
};

static void
led_clear_run_state (FpiSsm *ssm,
                     FpDevice *device)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (device);

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case LED_CLEAR_SEND:
      self->led_sending = TRUE;
      self->led_target_orange = FALSE;
      start_command (ssm, 0xae, led_white_payload,
                     sizeof (led_white_payload), 2);
      break;

    case LED_CLEAR_CHECK:
      {
        g_autoptr(GError) led_error = NULL;

        self->led_sending = FALSE;
        if (check_command_replies (self, 0xae, 2, NULL, NULL,
                                   &led_error))
          {
            self->led_orange = FALSE;
            fp_dbg ("GF3206 LED restored to white");
          }
        else
          {
            fp_warn ("GF3206 LED clear failed (%s); disabling LED control",
                     led_error->message);
            self->led_available = FALSE;
          }
        fpi_ssm_next_state (ssm);
        break;
      }

    default:
      g_assert_not_reached ();
    }
}

static void
led_clear_complete (FpiSsm *ssm,
                    FpDevice *device,
                    GError *error)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (device);

  if (error)
    {
      fp_warn ("GF3206 LED clear failed (%s); disabling LED control",
               error->message);
      self->led_available = FALSE;
      g_clear_error (&error);
    }

  self->led_sending = FALSE;
  self->led_started = FALSE;
  self->led_active = FALSE;
  self->deactivate_completed = TRUE;
  fpi_image_device_deactivate_complete (FP_IMAGE_DEVICE (self), NULL);

  if (self->scan_recovery_pending)
    {
      self->scan_recovery_pending = FALSE;
      run_scan_recovery_after_deactivate (self);
    }
}

static void
clear_led_and_deactivate (FpDevice *device)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (device);
  FpiSsm *ssm;

  self->led_active = FALSE;
  if (self->deactivate_in_progress || self->deactivate_completed)
    return;
  self->deactivate_in_progress = TRUE;
  if (!self->led_available || !self->led_orange)
    {
      self->led_sending = FALSE;
      self->led_started = FALSE;
      self->deactivate_completed = TRUE;
      fpi_image_device_deactivate_complete (FP_IMAGE_DEVICE (self), NULL);
      if (self->scan_recovery_pending)
        {
          self->scan_recovery_pending = FALSE;
          run_scan_recovery_after_deactivate (self);
        }
      return;
    }

  ssm = fpi_ssm_new (device, led_clear_run_state, LED_CLEAR_NUM_STATES);
  fpi_ssm_start (ssm, led_clear_complete);
}

static void
scan_complete (FpiSsm *ssm,
               FpDevice *device,
               GError *error)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (device);

  self->scan_ssm = NULL;
  self->scan_delayed = FALSE;

  if (self->led_sending)
    {
      fp_warn ("GF3206 LED command failed (%s); disabling LED control",
               error ? error->message : "unknown error");
      self->led_sending = FALSE;
      self->led_available = FALSE;
      self->led_started = FALSE;
      g_clear_error (&error);
    }

  if (self->deactivating)
    {
      clear_swipe_frames (self);
      g_clear_error (&error);
      clear_led_and_deactivate (device);
    }
  else if (error &&
           goodix55a2_error_is_recoverable_usb (error) &&
           self->scan_recovery_attempts <
             GOODIX55A2_SCAN_RECOVERY_MAX_ATTEMPTS)
    {
      /* A USB error during capture does not necessarily mean the sensor
       * is gone. Reset and re-open, then let the base report a retry;
       * the user can swipe again after the session is rebuilt. */
      reset_usb_and_reopen_scan (self, g_steal_pointer (&error));
    }
  else if (error)
    {
      self->scan_recovery_attempts = 0;
      fpi_image_device_session_error (FP_IMAGE_DEVICE (self), error);
    }
  else if (self->state == FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_ON ||
           self->state == FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_OFF ||
           self->state == FPI_IMAGE_DEVICE_STATE_CAPTURE)
    start_scan (self);
}

static void
start_scan (FpiDeviceGoodix55a2 *self)
{
  if (self->scan_ssm || self->deactivating)
    return;

  self->scan_ssm = fpi_ssm_new (FP_DEVICE (self), scan_run_state,
                                SCAN_NUM_STATES);
  fpi_ssm_start (self->scan_ssm, scan_complete);
}

static void
dev_activate (FpImageDevice *device)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (device);

  if (!self->tls_session || !goodix_tls_session_is_ready (self->tls_session) ||
      !self->calibration_valid)
    {
      fpi_image_device_activate_complete (
        device,
        fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                  "GF3206 session is not initialized"));
      return;
    }

  self->deactivating = FALSE;
  self->deactivate_completed = FALSE;
  self->deactivate_in_progress = FALSE;
  self->led_active = TRUE;
  self->led_started = FALSE;
  self->led_orange = FALSE;
  self->led_target_orange = FALSE;
  self->led_sending = FALSE;
  self->led_last_toggle = 0;
  g_clear_object (&self->io_cancellable);
  self->io_cancellable = g_cancellable_new ();
  self->finger_on_count = 0;
  self->finger_off_count = 0;
  clear_swipe_frames (self);
  fpi_image_device_activate_complete (device, NULL);
}

static void
dev_deactivate (FpImageDevice *device)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (device);

  self->deactivating = TRUE;
  self->led_active = FALSE;
  clear_swipe_frames (self);
  /* Finish the current command and consume its complete reply before stopping.
   * Cancelling the USB read leaves a TLS image in the endpoint; the next open
   * then reads that image as its firmware reply and may wedge the device.
   * scan_run_state/scan_complete observe deactivating at the frame boundary.
   * The existing USB transfer timeout bounds an unresponsive device.
   */

  if (!self->scan_ssm)
    {
      clear_led_and_deactivate (FP_DEVICE (self));
      return;
    }

  if (self->scan_delayed)
    {
      fpi_ssm_cancel_delayed_state_change (self->scan_ssm);
      self->scan_delayed = FALSE;
      fpi_ssm_mark_completed (self->scan_ssm);
    }
}

static void
dev_cancel (FpDevice *device)
{
  FpImageDevice *image_device = FP_IMAGE_DEVICE (device);

  /* Cancellation stops the current enroll/verify action, which for an image
   * device means tearing down the capture session. Go through the image
   * device core so it performs the valid AWAIT/CAPTURE -> DEACTIVATING
   * transition and invokes dev_deactivate(); the scan SSM then stops at the
   * next frame boundary and scan_complete() restores the LED and calls
   * deactivate_complete().
   *
   * We deliberately do not cancel io_cancellable mid-USB-transfer: doing so
   * leaves a decrypted TLS image in the endpoint that can be mis-parsed as a
   * firmware reply on the next open (see dev_deactivate). Finishing the
   * current frame (~45 ms) is bounded by the USB timeout.
   *
   * Calling deactivate_complete() directly from here would be wrong: the core
   * state is still CAPTURE, so its state assertion fails and the device stays
   * claimed. fpi_image_device_deactivate() is a no-op unless the image device
   * is active, and is idempotent if the core is already deactivating. */
  fpi_image_device_deactivate (image_device, TRUE);
}

static void
dev_change_state (FpImageDevice *device,
                  FpiImageDeviceState state)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (device);

  /* Ignore finger-status transitions while deactivating: the base has
   * already moved to DEACTIVATING and a late AWAIT_FINGER_OFF report
   * from the scan loop would hit the invalid DEACTIVATING ->
   * AWAIT_FINGER_OFF transition and abort deactivate_complete. */
  if (self->deactivating &&
      state != FPI_IMAGE_DEVICE_STATE_DEACTIVATING &&
      state != FPI_IMAGE_DEVICE_STATE_INACTIVE)
    return;

  self->state = state;
  switch (state)
    {
    case FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_ON:
      clear_swipe_frames (self);
      self->finger_on_count = 0;
      start_scan (self);
      break;

    case FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_OFF:
      self->finger_off_count = 0;
      start_scan (self);
      break;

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
  { .vid = 0x27c6, .pid = 0x55a2 },
  { .vid = 0, .pid = 0, .driver_data = 0 },
};

static void
fpi_device_goodix55a2_init (FpiDeviceGoodix55a2 *self)
{
  self->rx_buffer = g_byte_array_new ();
  self->config = g_byte_array_new ();
  g_byte_array_append (self->config, chip_config, sizeof (chip_config));
  self->baseline = g_new (guint16, GOODIX55A2_IMAGE_PIXELS);
  self->kr_q13 = g_new (guint16, GOODIX55A2_IMAGE_PIXELS);
  self->raw = g_new (guint16, GOODIX55A2_IMAGE_PIXELS);
  self->corrected = g_new (guint16, GOODIX55A2_IMAGE_PIXELS);
  self->state = FPI_IMAGE_DEVICE_STATE_INACTIVE;
}

static void
fpi_device_goodix55a2_finalize (GObject *object)
{
  FpiDeviceGoodix55a2 *self = FPI_DEVICE_GOODIX55A2 (object);

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  g_clear_object (&self->io_cancellable);
  g_clear_pointer (&self->rx_buffer, g_byte_array_unref);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  g_clear_pointer (&self->config, g_byte_array_unref);
  g_clear_pointer (&self->calibration_frames, g_free);
  g_clear_pointer (&self->baseline, g_free);
  g_clear_pointer (&self->kr_q13, g_free);
  g_clear_pointer (&self->raw, g_free);
#ifdef GOODIX55A2_USE_TOUCH
  g_clear_pointer (&self->touch_best_probe, goodix_touch_probe_free);
#endif /* GOODIX55A2_USE_TOUCH */
  g_clear_pointer (&self->corrected, g_free);
  clear_swipe_frames (self);

  G_OBJECT_CLASS (fpi_device_goodix55a2_parent_class)->finalize (object);
}

static void
fpi_device_goodix55a2_class_init (FpiDeviceGoodix55a2Class *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  FpDeviceClass *device_class = FP_DEVICE_CLASS (klass);
  FpImageDeviceClass *image_class = FP_IMAGE_DEVICE_CLASS (klass);

  object_class->finalize = fpi_device_goodix55a2_finalize;

  device_class->id = FP_COMPONENT;
  device_class->full_name = "Goodix GF3206";
  device_class->type = FP_DEVICE_TYPE_USB;
  device_class->id_table = id_table;
#if defined(HAVE_GOODIX_ENCLAVE) || defined(GOODIX55A2_USE_TOUCH)
  device_class->scan_type = FP_SCAN_TYPE_PRESS;
#else
  device_class->scan_type = FP_SCAN_TYPE_SWIPE;
#endif /* HAVE_GOODIX_ENCLAVE || GOODIX55A2_USE_TOUCH */
  /* The driver polls frames continuously while waiting for a touch, which
   * keeps the core's duty-cycle temperature estimate high even when the user
   * is not swiping. The reference bridge/TOD driver disables this model for
   * the same reason; the sensor itself does not need host thermal throttling. */
  device_class->temp_hot_seconds = -1;
  device_class->cancel = dev_cancel;

  image_class->img_width = GOODIX55A2_STRIPE_WIDTH;
#if defined(HAVE_GOODIX_ENCLAVE) || defined(GOODIX55A2_USE_TOUCH)
  image_class->img_height = GOODIX55A2_STRIPE_HEIGHT;
#else
  image_class->img_height = -1;
#endif /* HAVE_GOODIX_ENCLAVE || GOODIX55A2_USE_TOUCH */
  /* The generic bozorth3 threshold of 40 is too high for the narrow 176x54
   * strips: measured genuine swipes peak at ~27-29 (best of the enrolled
   * samples), while poor/partial swipes score 0-17 and a borderline
   * adjacent-finger swipe scored 24. 26 keeps the observed genuine matches
   * (27/28) working while rejecting the 24 borderline false match. The
   * sibling Goodix TLS driver goodix511 uses 24 for this sensor family. */
  image_class->bz3_threshold = 26;
#ifdef HAVE_GOODIX_ENCLAVE
  /* Enclave touch enroll captures 16 placements/edges across the finger. */
  image_class->algorithm = FPI_PRINT_ENCLAVE;
  device_class->nr_enroll_stages = GOODIX_ENCLAVE_ENROLL_MAX_FRAMES;
#elif defined(GOODIX55A2_USE_TOUCH)
  /* Unified goodix-touch enroll captures 16 placements/edges across the finger. */
  image_class->algorithm = FPI_PRINT_GOODIX_TOUCH;
  device_class->nr_enroll_stages = GOODIX_TOUCH_PROFILE_55A2.enroll_max_frames;
#endif /* HAVE_GOODIX_ENCLAVE / GOODIX55A2_USE_TOUCH */
  image_class->img_open = dev_open;
  image_class->img_close = dev_close;
  image_class->activate = dev_activate;
  image_class->deactivate = dev_deactivate;
  image_class->change_state = dev_change_state;
}
