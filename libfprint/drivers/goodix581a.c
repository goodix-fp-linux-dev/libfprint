/*
 * Goodix 27c6:581a (Xiaomi GM168) driver.
 *
 * Port of the community goodixtls581a driver (PR #48) onto the shared
 * goodix-tls-* cores (proto, psk, session, config, image). The exchange
 * plumbing and TLS pump follow goodix55x4.c; the activation sequence
 * (NOP, firmware, GM168 preset-PSK digest read, reset, SPI chip-ID
 * liveness, OTP read + patching, TLS, MCU config, 0xc4 x2, 0xd2, 0x36),
 * the single-touch scan (Mode 1 baseline, FDT down/up, Mode 5 capture)
 * and the baseline-subtracted high-pass image pipeline follow
 * goodix581a.c from the fork unmodified.
 *
 * UNVALIDATED ON HARDWARE: no 581a device or capture exists in this
 * tree. All constants are carried over from the fork. Opt-in only.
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
#define FP_COMPONENT "goodix581a"

#include "drivers_api.h"
#include "goodix581a.h"
#include "goodix-tls-image.h"
#include "goodix-tls-proto.h"
#include "goodix-tls-psk.h"
#include "goodix-tls-session.h"
#ifdef GOODIX581A_USE_TOUCH
#include "goodix-touch/goodix-touch-driver.h"
#endif /* GOODIX581A_USE_TOUCH */

#include "fpi-assembling.h"
#include "fpi-byte-utils.h"
#include "fpi-device.h"
#include "fpi-log.h"
#include "fp-image-device-private.h"

#include <string.h>

#define GOODIX581A_PPMM (500.0 / 25.4)
#define GOODIX581A_DUMP_ENV "GOODIX581A_DUMP_DIR"

typedef struct
{
  GByteArray *packet;
  gsize       write_offset;
  guint       reply_count;
  guint       replies_received;
  guint       timeout_ms;
} Goodix581aExchange;

#define GOODIX581A_CAL_CACHE_PATH "/var/lib/fprint/goodix581a-calibration.bin"

struct _FpiDeviceGoodix581a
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

  GoodixTlsSession *tls_session;
  guint8 tls_psk[GOODIX581A_PSK_LEN];

  /* Per-device copies of the config and payloads, patched from OTP. */
  guint8 mcu_config[GOODIX581A_CONFIG_LEN];
  guint8 fdt_down[sizeof (goodix581a_fdt_down)];
  guint8 fdt_up[sizeof (goodix581a_fdt_up)];
  guint8 get_image_mode1[sizeof (goodix581a_get_image_mode1)];
  guint8 get_image_mode5[sizeof (goodix581a_get_image_mode5)];
  guint8 payload_36[sizeof (goodix581a_payload_36)];

  guint activate_retries;
  guint spi_reset_retries;
  gboolean psk_mismatch;
  gchar psk_digest[65];
  guint32 chip_id;
  guint8 otp[64];
  gboolean otp_valid;

  guint16 *calibration_img; /* GOODIX581A_FRAME_SIZE u16, kept across touches */
  guint16 last_frame[GOODIX581A_FRAME_SIZE];
};

G_DECLARE_FINAL_TYPE (FpiDeviceGoodix581a, fpi_device_goodix581a, FPI,
                      DEVICE_GOODIX581A, FpImageDevice)
G_DEFINE_TYPE (FpiDeviceGoodix581a, fpi_device_goodix581a,
               FP_TYPE_IMAGE_DEVICE)

static const guint8 zero_payload[] = { 0x00, 0x00 };
static const guint8 firmware_payload[] = { 0x00, 0x00 };
static const guint8 nop_payload[] = { 0x00, 0x00, 0x00, 0x00 };

/* ---- USB exchange (mirrors goodix55x4.c) ---- */

static void exchange_free (Goodix581aExchange *exchange)
{
  g_clear_pointer (&exchange->packet, g_byte_array_unref);
  g_free (exchange);
}

static void exchange_read_more (FpiSsm *ssm);

static gboolean
exchange_consume_reply (FpiSsm *ssm)
{
  FpiDeviceGoodix581a *self = FPI_DEVICE_GOODIX581A (fpi_ssm_get_device (ssm));
  Goodix581aExchange *exchange = fpi_ssm_get_data (ssm);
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
  if (packet_len > GOODIX581A_MAX_TRANSFER)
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
          fp_warn ("581a: discarding %u unexpected bytes after reply",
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
  FpiDeviceGoodix581a *self = FPI_DEVICE_GOODIX581A (device);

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
  FpiDeviceGoodix581a *self = FPI_DEVICE_GOODIX581A (fpi_ssm_get_device (ssm));
  Goodix581aExchange *exchange = fpi_ssm_get_data (ssm);
  FpiUsbTransfer *transfer;

  if (exchange_consume_reply (ssm))
    return;

  transfer = fpi_usb_transfer_new (FP_DEVICE (self));
  fpi_usb_transfer_fill_bulk (transfer, self->bulk_in,
                              GOODIX581A_MAX_TRANSFER);
  transfer->ssm = ssm;
  transfer->short_is_error = FALSE;
  fpi_usb_transfer_submit (
    transfer,
    exchange->timeout_ms ? exchange->timeout_ms : GOODIX581A_USB_TIMEOUT,
    self->io_cancellable, exchange_read_cb, NULL);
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
  Goodix581aExchange *exchange = fpi_ssm_get_data (ssm);

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case EXCHANGE_WRITE:
      {
        FpiUsbTransfer *transfer = fpi_usb_transfer_new (device);
        gsize length = MIN ((gsize) 64, exchange->packet->len);

        fpi_usb_transfer_fill_bulk_full (
          transfer, FPI_DEVICE_GOODIX581A (device)->bulk_out,
          g_memdup2 (exchange->packet->data, length), length, g_free);
        transfer->ssm = ssm;
        transfer->short_is_error = TRUE;
        fpi_usb_transfer_submit (transfer, GOODIX581A_USB_TIMEOUT,
                                 FPI_DEVICE_GOODIX581A (device)->io_cancellable,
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
start_exchange_timeout (FpiSsm     *parent,
                        GByteArray *packet,
                        guint       reply_count,
                        guint       timeout_ms)
{
  FpiDeviceGoodix581a *self =
    FPI_DEVICE_GOODIX581A (fpi_ssm_get_device (parent));
  Goodix581aExchange *exchange = g_new0 (Goodix581aExchange, 1);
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
                          GOODIX581A_USB_TIMEOUT);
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

/* Like start_command, but with a custom timeout for the exchange's
 * read transfers (image captures). */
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

/* Reply count the fork's goodix_send_protocol expects: commands sent with
 * reply=TRUE yield an ACK plus a data reply (2), the rest only an ACK (1)
 * or nothing (0). The fork's 0xc4/0xd2/0x36/0xd6 all use reply=TRUE in the
 * original activate; 0xc4 in fact is sent with reply=FALSE in the fork's
 * activate_run_state (see ACTIVATE_CMD_C4_*), so map per call site. */
static gboolean
check_command_replies (FpiDeviceGoodix581a *self,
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

  /* Same as goodix55a2/55x4: outer 0xa0 packet, NOP inner command, inner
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

static void
release_interface (FpiDeviceGoodix581a *self, GError **error);

static gboolean
claim_interface (FpiDeviceGoodix581a *self, GError **error)
{
  GUsbDevice *usb = fpi_device_get_usb_device (FP_DEVICE (self));

  if (!g_usb_device_set_configuration (usb, 1, error))
    return FALSE;
  if (!g_usb_device_claim_interface (usb, 0, 0, error))
    return FALSE;
  self->interface_number = 0;
  self->bulk_in = 0x83;
  self->bulk_out = 0x01;
  self->claimed = TRUE;
  return TRUE;
}

static void
dev_open (FpImageDevice *device)
{
  FpiDeviceGoodix581a *self = FPI_DEVICE_GOODIX581A (device);
  g_autoptr(GError) error = NULL;

  /* Default key until the GM168 digest read in activate selects one. */
  memset (self->tls_psk, 0, sizeof (self->tls_psk));
  if (!claim_interface (self, &error))
    {
      fpi_image_device_open_complete (device, g_steal_pointer (&error));
      return;
    }
  g_clear_object (&self->io_cancellable);
  self->io_cancellable = g_cancellable_new ();
  g_byte_array_set_size (self->rx_buffer, 0);
  fpi_image_device_open_complete (device, NULL);
}

static void
dev_close (FpImageDevice *device)
{
  FpiDeviceGoodix581a *self = FPI_DEVICE_GOODIX581A (device);

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  explicit_bzero (self->tls_psk, sizeof (self->tls_psk));
  g_clear_object (&self->io_cancellable);
  g_byte_array_set_size (self->rx_buffer, 0);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  g_clear_pointer (&self->calibration_img, g_free);
  release_interface (self, NULL);
  fpi_image_device_close_complete (device, NULL);
}

static void
release_interface (FpiDeviceGoodix581a *self, GError **error)
{
  if (self->claimed)
    {
      GUsbDevice *usb = fpi_device_get_usb_device (FP_DEVICE (self));
      g_usb_device_release_interface (usb, self->interface_number, 0, error);
      self->claimed = FALSE;
    }
}

static void
goodix581a_reset_payloads (FpiDeviceGoodix581a *self)
{
  memcpy (self->mcu_config, goodix581a_config, sizeof (self->mcu_config));
  memcpy (self->fdt_down, goodix581a_fdt_down, sizeof (self->fdt_down));
  memcpy (self->fdt_up, goodix581a_fdt_up, sizeof (self->fdt_up));
  memcpy (self->get_image_mode1, goodix581a_get_image_mode1,
          sizeof (self->get_image_mode1));
  memcpy (self->get_image_mode5, goodix581a_get_image_mode5,
          sizeof (self->get_image_mode5));
  memcpy (self->payload_36, goodix581a_payload_36, sizeof (self->payload_36));
}

/* ---- activation ---- */

enum activate_states
{
  ACTIVATE_READ_AND_NOP,
  ACTIVATE_READ_FIRMWARE,
  ACTIVATE_FIRMWARE_CHECK,
  ACTIVATE_PSK_SEND,
  ACTIVATE_PSK_CHECK,
  ACTIVATE_RESET,
  ACTIVATE_RESET_CHECK,
  ACTIVATE_READ_REG,
  ACTIVATE_CHIP_ID_CHECK,
  ACTIVATE_READ_OTP,
  ACTIVATE_OTP_CHECK,
  ACTIVATE_CMD_D6,
  ACTIVATE_CMD_D6_CHECK,
  ACTIVATE_INIT_TLS,
  ACTIVATE_UPLOAD_MCU_CONFIG,
  ACTIVATE_CONFIG_CHECK,
  ACTIVATE_CMD_C4_1,
  ACTIVATE_CMD_C4_1_CHECK,
  ACTIVATE_CMD_C4_2,
  ACTIVATE_CMD_C4_2_CHECK,
  ACTIVATE_CMD_D2,
  ACTIVATE_CMD_D2_CHECK,
  ACTIVATE_CMD_36,
  ACTIVATE_CMD_36_CHECK,
  ACTIVATE_NUM_STATES,
};

/* GM168SEC exposes SHA256(PSK) under preset-PSK tag 0xbb020001 (a 16-byte
 * request body: length, offset, tag, reserved as LE u32s). A digest cannot
 * be turned back into the key, so we compare it against the keys we know
 * and hand the matching one to OpenSSL. Factory units are provisioned
 * with a random per-device key, so an unknown digest has to be re-keyed;
 * it cannot be derived here. */
static gboolean
select_psk_from_digest (FpiDeviceGoodix581a *self,
                        const guint8        *digest,
                        gsize                digest_len)
{
  g_autofree gchar *digest_str = NULL;

  if (digest_len != 32)
    return FALSE;
  digest_str = g_strdup_printf ("%02x%02x%02x%02x%02x%02x%02x%02x"
                               "%02x%02x%02x%02x%02x%02x%02x%02x"
                               "%02x%02x%02x%02x%02x%02x%02x%02x"
                               "%02x%02x%02x%02x%02x%02x%02x%02x",
                               digest[0], digest[1], digest[2], digest[3],
                               digest[4], digest[5], digest[6], digest[7],
                               digest[8], digest[9], digest[10], digest[11],
                               digest[12], digest[13], digest[14], digest[15],
                               digest[16], digest[17], digest[18], digest[19],
                               digest[20], digest[21], digest[22], digest[23],
                               digest[24], digest[25], digest[26], digest[27],
                               digest[28], digest[29], digest[30], digest[31]);

  for (guint i = 0; i < goodix581a_psk_candidate_count; i++)
    {
      const Goodix581aPskCandidate *candidate =
        &goodix581a_psk_candidates[i];
      g_autofree gchar *candidate_digest =
        g_compute_checksum_for_data (G_CHECKSUM_SHA256,
                                     candidate->key,
                                     candidate->length);

      if (g_strcmp0 (digest_str, candidate_digest) == 0)
        {
          memcpy (self->tls_psk, candidate->key, candidate->length);
          self->psk_mismatch = FALSE;
          self->psk_digest[0] = '\0';
          fp_warn ("581a: sensor PSK matches the %s key; using it for TLS",
                   candidate->name);
          return TRUE;
        }
    }

  self->psk_mismatch = TRUE;
  g_strlcpy (self->psk_digest, digest_str, sizeof (self->psk_digest));
  fp_warn ("581a: sensor PSK digest %s is not a known key; the sensor "
           "holds a random per-device PSK. Re-key it with the "
           "provisioning tool from the goodix-fingerprint-drivers "
           "repository (or extract the Windows-provisioned key); "
           "trying the default key anyway", digest_str);
  return FALSE;
}

static void activate_tls_run_state (FpiSsm *ssm, FpDevice *device);
enum activate_tls_states
{
  TLS_CONNECT_SEND,
  TLS_CONNECT_PROCESS,
  TLS_FINISH_PROCESS,
  TLS_SETTLE,
  TLS_NUM_STATES,
};

static void
activate_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix581a *self = FPI_DEVICE_GOODIX581A (device);
  g_autoptr(GError) error = NULL;

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case ACTIVATE_READ_AND_NOP:
      start_exchange (ssm, build_nop_preamble (), 0);
      break;

    case ACTIVATE_READ_FIRMWARE:
      start_command (ssm, 0xa8, firmware_payload,
                     sizeof (firmware_payload), 2);
      break;

    case ACTIVATE_FIRMWARE_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;

        if (check_command_replies (self, 0xa8, 2, &payload, &payload_len,
                                   &error) && payload_len > 0)
          fp_dbg ("581a firmware version: %.*s", (int) payload_len,
                  (const char *) payload);
        else if (error)
          {
            fp_warn ("581a: firmware version query failed: %s",
                     error->message);
            g_clear_error (&error);
          }
      }
      fpi_ssm_next_state (ssm);
      break;

    case ACTIVATE_PSK_SEND:
      {
        /* GM168 16-byte body: length, offset, tag, reserved (LE u32s).
         * Reply: status byte, then GoodixPresetPsk {flags, length} LE,
         * then the digest bytes. */
        guint8 payload[16] = { 0 };
        guint32 len32 = GUINT32_TO_LE (32);
        guint32 tag32 = GUINT32_TO_LE (GOODIX581A_PSK_TAG);
        memcpy (payload, &len32, 4);
        memcpy (payload + 8, &tag32, 4);
        start_command (ssm, 0xe4, payload, sizeof (payload), 2);
      }
      break;

    case ACTIVATE_PSK_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;

        /* Some firmware rejects the read in application mode; the TLS
         * handshake is the authoritative check, so keep going. */
        if (check_command_replies (self, 0xe4, 2, &payload, &payload_len,
                                   &error))
          {
            if (payload_len >= 9 && payload[0] == 0x00 &&
                FP_READ_UINT32_LE (payload + 1) == GOODIX581A_PSK_TAG &&
                FP_READ_UINT32_LE (payload + 5) == 32)
              (void) select_psk_from_digest (self, payload + 9,
                                             payload_len - 9);
            else
              fp_dbg ("581a: preset PSK not readable");
          }
        else if (error)
          {
            fp_warn ("581a: preset PSK read failed: %s", error->message);
            g_clear_error (&error);
          }
      }
      fpi_ssm_next_state (ssm);
      break;

    case ACTIVATE_RESET:
      {
        guint8 reset_payload[] = { 0x05, 0x14 };
        start_command (ssm, 0xa2, reset_payload, sizeof (reset_payload), 2);
      }
      break;

    case ACTIVATE_RESET_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;

        if (!check_command_replies (self, 0xa2, 2, &payload, &payload_len,
                                    &error))
          goto failure;
        if (payload_len > 0)
          fp_warn ("581a: reset reply (%zu bytes)", payload_len);
        /* Wait 15 ms before probing SPI register 0x0000 so the sensor
         * die finishes waking up (matching Windows Sleep(10)). */
      }
      fpi_ssm_next_state_delayed (ssm, 15);
      break;

    case ACTIVATE_READ_REG:
      {
        guint8 reg_payload[] = { 0x00, 0x00, 0x00, 0x04, 0x00 };
        start_command (ssm, 0x82, reg_payload, sizeof (reg_payload), 2);
      }
      break;

    case ACTIVATE_CHIP_ID_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;

        if (!check_command_replies (self, 0x82, 2, &payload, &payload_len,
                                    &error))
          goto failure;
        if (payload_len >= 4)
          {
            self->chip_id = ((guint32) payload[0] << 24) |
                           ((guint32) payload[1] << 16) |
                           ((guint32) payload[2] << 8) | payload[3];
            fp_warn ("581a: sensor chip ID %02x %02x %02x %02x",
                     payload[0], payload[1], payload[2], payload[3]);
          }
        else
          {
            self->chip_id = 0;
            fp_warn ("581a: chip ID reply has unexpected length %zu",
                     payload_len);
          }

        if (self->chip_id == 0)
          {
            if (self->spi_reset_retries < 1)
              {
                self->spi_reset_retries++;
                fp_warn ("581a: sensor die did not answer SPI (chip ID "
                         "00 00 00 00); retrying sensor reset");
                fpi_ssm_jump_to_state_delayed (ssm, ACTIVATE_RESET, 20);
                break;
              }
            g_set_error_literal (&error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                                 "581a: sensor die did not answer SPI "
                                 "after reset (chip ID 00 00 00 00)");
            goto failure;
          }
      }
      fpi_ssm_next_state (ssm);
      break;

    case ACTIVATE_READ_OTP:
      {
        guint8 otp_payload[] = { 0x40, 0x00 };
        start_command (ssm, 0xa6, otp_payload, sizeof (otp_payload), 2);
      }
      break;

    case ACTIVATE_OTP_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;

        if (!check_command_replies (self, 0xa6, 2, &payload, &payload_len,
                                    &error))
          goto failure;
        if (payload_len == sizeof (self->otp))
          {
            Goodix581aOtpCalib calib;

            memcpy (self->otp, payload, sizeof (self->otp));
            self->otp_valid = TRUE;
            goodix581a_decode_otp (self->otp, &calib);
            goodix581a_apply_otp_to_payloads (&calib,
                                              self->mcu_config,
                                              sizeof (self->mcu_config),
                                              self->fdt_down,
                                              sizeof (self->fdt_down),
                                              self->fdt_up,
                                              sizeof (self->fdt_up),
                                              self->get_image_mode1,
                                              sizeof (self->get_image_mode1),
                                              self->get_image_mode5,
                                              sizeof (self->get_image_mode5),
                                              self->payload_36,
                                              sizeof (self->payload_36));
            fp_warn ("581a: OTP calibration applied: dac_src=%d dacs=%02x %02x "
                     "%02x %02x tcode=%s0x%03x diff=0x%02x fdt_offset=%s%u "
                     "(crc ft=%d/%d mt=%d/%d, cfg_csum=%02x%02x)",
                     calib.dac_source, calib.dac[0], calib.dac[1],
                     calib.dac[2], calib.dac[3],
                     calib.has_tcode_diff ? "" : "default/", calib.tcode,
                     calib.diff,
                     calib.has_fdt_offset ? "" : "none/", calib.fdt_offset,
                     calib.ft_info_valid, calib.ft_dac_valid,
                     calib.mt_info_valid, calib.mt_dac_valid,
                     self->mcu_config[254], self->mcu_config[255]);
          }
        else
          fp_warn ("581a: OTP reply has unexpected length %zu (expected %zu)",
                   payload_len, sizeof (self->otp));
      }
      fpi_ssm_next_state (ssm);
      break;

    case ACTIVATE_CMD_D6:
      {
        guint8 d6_payload[] = { 0x00, 0x00 };
        start_command (ssm, 0xd6, d6_payload, sizeof (d6_payload), 2);
      }
      break;

    case ACTIVATE_CMD_D6_CHECK:
      if (!check_command_replies (self, 0xd6, 2, NULL, NULL, &error))
        {
          fp_warn ("581a: 0xd6 reply failed: %s", error->message);
          g_clear_error (&error);
        }
      fpi_ssm_next_state (ssm);
      break;

    case ACTIVATE_INIT_TLS:
      g_clear_pointer (&self->tls_session, goodix_tls_session_free);
      self->tls_session = goodix_tls_session_new (
        self->tls_psk, GOODIX_TLS_SESSION_IDENTITY, &error);
      if (!self->tls_session)
        goto failure;
      /* Handshake as a sub-SSM; parent advances on completion. */
      fpi_ssm_start_subsm (ssm,
                           fpi_ssm_new (FP_DEVICE (self),
                                        activate_tls_run_state,
                                        TLS_NUM_STATES));
      break;

    case ACTIVATE_UPLOAD_MCU_CONFIG:
      start_command (ssm, 0x90, self->mcu_config, sizeof (self->mcu_config), 2);
      break;

    case ACTIVATE_CONFIG_CHECK:
      if (!check_command_replies (self, 0x90, 2, NULL, NULL, &error))
        goto failure;
      fpi_ssm_next_state (ssm);
      break;

    case ACTIVATE_CMD_C4_1:
      {
        guint8 c4_payload[] = { 0x01, 0x00 };
        /* Fork sends 0xc4 with reply=FALSE (ACK only). */
        start_command (ssm, 0xc4, c4_payload, sizeof (c4_payload), 1);
      }
      break;

    case ACTIVATE_CMD_C4_1_CHECK:
      if (!check_command_replies (self, 0xc4, 1, NULL, NULL, &error))
        {
          fp_warn ("581a: 0xc4 reply failed: %s", error->message);
          g_clear_error (&error);
        }
      fpi_ssm_next_state (ssm);
      break;

    case ACTIVATE_CMD_C4_2:
      {
        guint8 c4_payload[] = { 0x01, 0x00 };
        start_command (ssm, 0xc4, c4_payload, sizeof (c4_payload), 1);
      }
      break;

    case ACTIVATE_CMD_C4_2_CHECK:
      if (!check_command_replies (self, 0xc4, 1, NULL, NULL, &error))
        {
          fp_warn ("581a: 0xc4 reply failed: %s", error->message);
          g_clear_error (&error);
        }
      fpi_ssm_next_state (ssm);
      break;

    case ACTIVATE_CMD_D2:
      {
        guint8 d2_payload[] = { 0x00, 0x00 };
        start_command (ssm, 0xd2, d2_payload, sizeof (d2_payload), 2);
      }
      break;

    case ACTIVATE_CMD_D2_CHECK:
      if (!check_command_replies (self, 0xd2, 2, NULL, NULL, &error))
        {
          fp_warn ("581a: 0xd2 reply failed: %s", error->message);
          g_clear_error (&error);
        }
      fpi_ssm_next_state (ssm);
      break;

    case ACTIVATE_CMD_36:
      start_command (ssm, 0x36, self->payload_36, sizeof (self->payload_36), 2);
      break;

    case ACTIVATE_CMD_36_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;

        if (check_command_replies (self, 0x36, 2, &payload, &payload_len,
                                   &error) && payload_len > 0)
          fp_warn ("581a: command reply (%zu bytes)", payload_len);
        else if (error)
          {
            fp_warn ("581a: command reply failed: %s", error->message);
            g_clear_error (&error);
          }
      }
      fpi_ssm_next_state (ssm);
      break;

    default:
      g_assert_not_reached ();
    }

  return;

failure:
  fpi_ssm_mark_failed (ssm, g_steal_pointer (&error));
}

/* TLS handshake sub-SSM, started from ACTIVATE_INIT_TLS. */
static void
activate_tls_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix581a *self = FPI_DEVICE_GOODIX581A (device);
  g_autoptr(GError) error = NULL;

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case TLS_CONNECT_SEND:
      start_command (ssm, 0xd0, zero_payload, sizeof (zero_payload), 2);
      break;

    case TLS_CONNECT_PROCESS:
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
                                 "Invalid 581a TLS connect reply count");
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
                                   "581a TLS produced no server flight");
            goto failure;
          }
        packet = goodix_tls_build_tls (server_flight->data,
                                       server_flight->len);
        start_exchange (ssm, packet, 3);
        break;
      }

    case TLS_FINISH_PROCESS:
      {
        g_autoptr(GByteArray) server_flight = NULL;
        g_autoptr(GByteArray) packet = NULL;

        if (!self->last_replies || self->last_replies->len != 3)
          {
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_PROTO,
                                 "Invalid 581a TLS handshake reply count");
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
                                 "581a TLS handshake did not complete");
            goto failure;
          }

        server_flight = goodix_tls_session_drain (self->tls_session,
                                                  &error);
        if (!server_flight || server_flight->len == 0)
          {
            if (!error)
              g_set_error_literal (&error, FP_DEVICE_ERROR,
                                   FP_DEVICE_ERROR_PROTO,
                                   "581a TLS produced no final flight");
            goto failure;
          }
        packet = goodix_tls_build_tls (server_flight->data,
                                       server_flight->len);
        start_exchange (ssm, packet, 0);
        break;
      }

    case TLS_SETTLE:
      fpi_ssm_next_state_delayed (ssm, 10);
      break;

    default:
      g_assert_not_reached ();
    }

  return;

failure:
  fpi_ssm_mark_failed (ssm, g_steal_pointer (&error));
}

/* ACTIVATE_INIT_TLS starts the TLS child as a sub-SSM of the activate
 * machine; the parent advances to ACTIVATE_UPLOAD_MCU_CONFIG on
 * completion. */
static void
activate_complete (FpiSsm *ssm, FpDevice *device, GError *error)
{
  FpiDeviceGoodix581a *self = FPI_DEVICE_GOODIX581A (device);

  if (!error)
    {
      self->activate_retries = 0;
      if (self->psk_mismatch)
        {
          fp_warn ("581a: handshake succeeded although the PSK digest %s is "
                   "not a known key; the digest does not identify the TLS key",
                   self->psk_digest);
          self->psk_mismatch = FALSE;
          self->psk_digest[0] = '\0';
        }
      fp_dbg ("581a activation successfully completed!");
      fpi_image_device_activate_complete (FP_IMAGE_DEVICE (device), NULL);
      return;
    }

  fp_err ("581a failed during activation: %s (code: %d)", error->message,
          error->code);

  /* A key mismatch is persistent: the sensor stores a PSK that does not
   * match any key the driver knows, so neither the protocol reset nor a
   * USB port reset can make the handshake succeed. Report the digest
   * instead of retrying. */
  if (self->psk_mismatch)
    {
      GError *psk_error =
        g_error_new (G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                     "581a: the sensor's PSK is not a known key "
                     "(SHA256(PSK)=%s). Factory units use a random per-device "
                     "key, so re-key the sensor with tools/provision_psk_581a.py "
                     "from the goodix-fingerprint-drivers repository, or "
                     "extract the Windows-provisioned key. Resetting the sensor "
                     "cannot help (%s)",
                     self->psk_digest, error->message);

      self->activate_retries = 0;
      g_clear_error (&error);
      fpi_image_device_activate_complete (FP_IMAGE_DEVICE (device), psk_error);
      return;
    }

  if (self->activate_retries < 1)
    {
      GError *cleanup_error = NULL;
      gboolean spi_unresponsive = (self->chip_id == 0);

      self->activate_retries++;
      self->spi_reset_retries = 0;
      self->chip_id = 0;
      self->otp_valid = FALSE;
      goodix581a_reset_payloads (self);
      g_clear_error (&error);
      fp_warn ("581a: restarting activation after %s",
               spi_unresponsive ? "unresponsive sensor SPI" : "a failed TLS setup");

      g_clear_pointer (&self->tls_session, goodix_tls_session_free);
      explicit_bzero (self->tls_psk, sizeof (self->tls_psk));
      memset (self->tls_psk, 0, sizeof (self->tls_psk));

      /* USB port reset: drop the claim, reset, re-claim. */
      release_interface (self, NULL);
      if (!g_usb_device_reset (fpi_device_get_usb_device (FP_DEVICE (self)),
                               &cleanup_error))
        {
          fp_warn ("581a: could not reset the sensor: %s",
                   cleanup_error->message);
          g_clear_error (&cleanup_error);
        }
      else if (!claim_interface (self, &cleanup_error))
        {
          fp_warn ("581a: could not re-claim the sensor: %s",
                   cleanup_error->message);
          g_clear_error (&cleanup_error);
        }

      fpi_ssm_start (fpi_ssm_new (FP_DEVICE (self), activate_run_state,
                                 ACTIVATE_NUM_STATES),
                     activate_complete);
      return;
    }

  if (self->chip_id == 0)
    fp_warn ("581a: the sensor die remains unresponsive over SPI (chip ID "
             "00 00 00 00); power-cycle the machine or check hardware if this "
             "persists");
  else
    fp_warn ("581a: the sensor keeps rejecting the TLS handshake; power-cycle "
             "the machine if this persists");
  self->activate_retries = 0;
  fpi_image_device_activate_complete (FP_IMAGE_DEVICE (device), error);
}

static void
dev_activate (FpImageDevice *device)
{
  FpiDeviceGoodix581a *self = FPI_DEVICE_GOODIX581A (device);

  if (!self->claimed)
    {
      fpi_image_device_activate_complete (
        device,
        fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                  "581a device is not open"));
      return;
    }
  self->deactivating = FALSE;
  self->activate_retries = 0;
  self->spi_reset_retries = 0;
  self->psk_mismatch = FALSE;
  self->psk_digest[0] = '\0';
  self->chip_id = 0;
  self->otp_valid = FALSE;
  goodix581a_reset_payloads (self);
  memset (self->tls_psk, 0, sizeof (self->tls_psk));
  fpi_ssm_start (fpi_ssm_new (FP_DEVICE (self), activate_run_state,
                             ACTIVATE_NUM_STATES),
                 activate_complete);
}

/* ---- image capture ---- */

typedef struct
{
  const guint8 *payload;
  gsize         payload_len;
} Goodix581aCapture;

static void
capture_free (Goodix581aCapture *capture)
{
  g_free (capture);
}

enum capture_states
{
  CAPTURE_SEND,
  CAPTURE_DECRYPT,
  CAPTURE_NUM_STATES,
};

static void
capture_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix581a *self = FPI_DEVICE_GOODIX581A (device);
  Goodix581aCapture *capture = fpi_ssm_get_data (ssm);
  g_autoptr(GError) error = NULL;

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case CAPTURE_SEND:
      start_command_timeout (ssm, 0x20, capture->payload,
                             capture->payload_len, 2,
                             GOODIX581A_IMAGE_TIMEOUT);
      break;

    case CAPTURE_DECRYPT:
      {
        const guint8 *tls_payload;
        gsize tls_len;
        GByteArray *reply;
        g_autoptr(GByteArray) plaintext = g_byte_array_sized_new (
          GOODIX581A_RAW_FRAME_SIZE);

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

        while (plaintext->len < GOODIX581A_RAW_FRAME_SIZE)
          {
            guint8 buffer[GOODIX581A_RAW_FRAME_SIZE];
            gssize length = goodix_tls_session_read (
              self->tls_session, buffer,
              GOODIX581A_RAW_FRAME_SIZE - plaintext->len, &error);

            if (length > 0)
              {
                g_byte_array_append (plaintext, buffer, length);
                continue;
              }

            if (length == 0)
              {
                g_set_error_literal (&error, FP_DEVICE_ERROR,
                                     FP_DEVICE_ERROR_PROTO,
                                     "Incomplete 581a TLS image record");
                goto capture_failure;
              }

            goto capture_failure;
          }

        if (!goodix581a_unpack_frame (plaintext->data,
                                      GOODIX581A_PACKED_FRAME_SIZE,
                                      self->last_frame, &error))
          goto capture_failure;

        fpi_ssm_mark_completed (ssm);
        break;
      }

    invalid_capture:
      g_set_error_literal (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Invalid 581a capture reply count");
    capture_failure:
      fpi_ssm_mark_failed (ssm, g_steal_pointer (&error));
      break;

    default:
      g_assert_not_reached ();
    }
}

static void
start_capture (FpiSsm            *parent,
               const guint8      *payload,
               gsize              payload_len)
{
  Goodix581aCapture *capture = g_new0 (Goodix581aCapture, 1);
  FpiSsm *child;

  capture->payload = payload;
  capture->payload_len = payload_len;

  child = fpi_ssm_new (fpi_ssm_get_device (parent),
                       capture_run_state, CAPTURE_NUM_STATES);
  fpi_ssm_set_data (child, capture, (GDestroyNotify) capture_free);
  fpi_ssm_start_subsm (parent, child);
}

/* ---- scan: baseline -> FDT down -> Mode 5 -> FDT up ---- */

enum scan_states
{
  SCAN_CALIBRATE,
  SCAN_CALIBRATE_STASH,
  SCAN_ARM_TOUCH,
  SCAN_ARM_TOUCH_CHECK,
  SCAN_CAPTURE,
  SCAN_PROCESS,
  SCAN_AWAIT_UP,
  SCAN_AWAIT_UP_CHECK,
  SCAN_NUM_STATES,
};

static gint
compare_ints (const void *a, const void *b)
{
  int arg1 = *(const int *) a;
  int arg2 = *(const int *) b;
  return (arg1 > arg2) - (arg1 < arg2);
}

static void
goodix581a_dump_frame (const guint8 *data)
{
  const gchar *dir = g_getenv (GOODIX581A_DUMP_ENV);
  static guint counter = 0;

  if (dir == NULL || *dir == '\0')
    return;

  g_autofree gchar *name = g_strdup_printf ("581a-%" G_GINT64_FORMAT "-%03u.pgm",
                                            g_get_real_time (), counter++);
  g_autofree gchar *path = g_build_filename (dir, name, NULL);
  g_autofree gchar *header = g_strdup_printf ("P5\n%d %d\n255\n",
                                              GOODIX581A_WIDTH,
                                              GOODIX581A_HEIGHT);
  const gsize header_len = strlen (header);
  const gsize image_len = GOODIX581A_FRAME_SIZE;
  g_autofree guint8 *pgm = g_malloc (header_len + image_len);

  memcpy (pgm, header, header_len);
  memcpy (pgm + header_len, data, image_len);

  if (g_file_set_contents (path, (const gchar *) pgm,
                           (gssize) (header_len + image_len), NULL))
    fp_dbg ("581a: saved diagnostic frame %s", path);
  else
    fp_warn ("581a: failed to save diagnostic frame %s", path);
}

/* Port of on_581a_mode5_read: baseline subtraction, 3x3 high-pass,
 * p3/p97 normalization, inverted output. Returns a new FpImage. */
static FpImage *
process_frame (FpiDeviceGoodix581a *self)
{
  const guint16 *raw_frame = self->last_frame;
  const guint16 *calibration = self->calibration_img;

  double sum_baseline = 0.0;
  double sum_scan = 0.0;
  double sum_baseline_sq = 0.0;
  double sum_baseline_scan = 0.0;
  guint n_fit = 0;
  for (guint i = 0; i < GOODIX581A_FRAME_SIZE; i++)
    {
      const double baseline = calibration ? calibration[i] : 0;
      const double scan = raw_frame[i];

      if (baseline == 0.0 && scan == 0.0)
        continue;

      sum_baseline += baseline;
      sum_scan += scan;
      sum_baseline_sq += baseline * baseline;
      sum_baseline_scan += baseline * scan;
      n_fit++;
    }

  double gain = 1.0;
  double offset = 0.0;
  if (n_fit > 0)
    {
      const double denominator = n_fit * sum_baseline_sq - sum_baseline * sum_baseline;
      if (denominator > 0.0)
        gain = (n_fit * sum_baseline_scan - sum_baseline * sum_scan) / denominator;
      offset = (sum_scan - gain * sum_baseline) / n_fit;
    }

  /* LSQ flat-field: subtract the fitted line (gain * baseline + offset)
   * instead of the raw baseline, so illumination/gain drift between the
   * Mode 1 reference and the Mode 5 capture is removed (the fit was
   * previously computed for diagnostics only). */
  gint32 residual[GOODIX581A_FRAME_SIZE];
  for (int y = 0; y < GOODIX581A_HEIGHT; y++)
    {
      for (int x = 0; x < GOODIX581A_WIDTH; x++)
        {
          int idx = y * GOODIX581A_WIDTH + x;
          const gint32 baseline = calibration ? calibration[idx] : 0;
          residual[idx] = raw_frame[idx] -
                          (gint32) (gain * baseline + offset);
        }
    }

  gint32 highpass[GOODIX581A_FRAME_SIZE];
  gint32 active_vals[GOODIX581A_FRAME_SIZE];
  gint32 residual_vals[GOODIX581A_FRAME_SIZE];
  int n_active = 0;
  int n_residual = 0;

  for (int y = 0; y < GOODIX581A_HEIGHT; y++)
    {
      for (int x = 0; x < GOODIX581A_WIDTH; x++)
        {
          gint32 blur_sum = 0;
          for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++)
              {
                const int sy = CLAMP (y + dy, 0, GOODIX581A_HEIGHT - 1);
                const int sx = CLAMP (x + dx, 0, GOODIX581A_WIDTH - 1);
                blur_sum += residual[sy * GOODIX581A_WIDTH + sx];
              }

          highpass[y * GOODIX581A_WIDTH + x] =
            residual[y * GOODIX581A_WIDTH + x] - blur_sum / 9;
        }
    }

  for (int y = 2; y < GOODIX581A_HEIGHT - 2; y++)
    for (int x = 2; x < GOODIX581A_WIDTH - 2; x++)
      {
        active_vals[n_active++] = highpass[y * GOODIX581A_WIDTH + x];
        residual_vals[n_residual++] = residual[y * GOODIX581A_WIDTH + x];
      }

  gint32 p5 = 0, p95 = 0;
  gint32 r5 = 0, r95 = 0;
  gboolean has_usable_contrast = FALSE;
  if (n_active > 50)
    {
      qsort (active_vals, n_active, sizeof (gint32), compare_ints);
      p5 = active_vals[n_active * 3 / 100];
      p95 = active_vals[n_active * 97 / 100];
      has_usable_contrast = p95 - p5 >= 12;
    }
  if (n_residual > 50)
    {
      qsort (residual_vals, n_residual, sizeof (gint32), compare_ints);
      r5 = residual_vals[n_residual * 5 / 100];
      r95 = residual_vals[n_residual * 95 / 100];
    }

  double hp_mean = 0.0, hp_var = 0.0, hp_cov_x = 0.0, hp_cov_y = 0.0;
  int n_ac = 0, n_x = 0, n_y = 0;
  for (int y = 2; y < GOODIX581A_HEIGHT - 2; y++)
    for (int x = 2; x < GOODIX581A_WIDTH - 2; x++)
      {
        hp_mean += highpass[y * GOODIX581A_WIDTH + x];
        n_ac++;
      }
  hp_mean /= n_ac > 0 ? n_ac : 1;

  for (int y = 2; y < GOODIX581A_HEIGHT - 2; y++)
    for (int x = 2; x < GOODIX581A_WIDTH - 2; x++)
      {
        const double t = highpass[y * GOODIX581A_WIDTH + x] - hp_mean;
        hp_var += t * t;
      }
  for (int y = 2; y < GOODIX581A_HEIGHT - 2; y++)
    for (int x = 2; x < GOODIX581A_WIDTH - 3; x++)
      {
        const int idx = y * GOODIX581A_WIDTH + x;
        hp_cov_x += (highpass[idx] - hp_mean) * (highpass[idx + 1] - hp_mean);
        n_x++;
      }
  for (int y = 2; y < GOODIX581A_HEIGHT - 3; y++)
    for (int x = 2; x < GOODIX581A_WIDTH - 2; x++)
      {
        const int idx = y * GOODIX581A_WIDTH + x;
        hp_cov_y += (highpass[idx] - hp_mean) *
                    (highpass[idx + GOODIX581A_WIDTH] - hp_mean);
        n_y++;
      }

  const double ac_x = n_x > 0 && hp_var > 0 ? (hp_cov_x / n_x) / (hp_var / n_ac) : 0.0;
  const double ac_y = n_y > 0 && hp_var > 0 ? (hp_cov_y / n_y) / (hp_var / n_ac) : 0.0;

  g_message ("581a capture: baseline=%.1f scan=%.1f fit_gain=%.4f fit_offset=%.1f "
             "residual[p5=%d p95=%d] highpass[p3=%d p97=%d] ac_x=%.3f ac_y=%.3f "
             "usable=%d",
             n_fit ? sum_baseline / n_fit : 0.0,
             n_fit ? sum_scan / n_fit : 0.0,
             gain, offset, r5, r95, p5, p95, ac_x, ac_y,
             has_usable_contrast);

  FpImage *img = fp_image_new (GOODIX581A_WIDTH, GOODIX581A_HEIGHT);
  img->flags |= FPI_IMAGE_PARTIAL;
  img->ppmm = GOODIX581A_PPMM;

  for (int y = 0; y < GOODIX581A_HEIGHT; y++)
    {
      for (int x = 0; x < GOODIX581A_WIDTH; x++)
        {
          int idx = y * GOODIX581A_WIDTH + x;
          if (!has_usable_contrast || x < 2 || x >= GOODIX581A_WIDTH - 2 ||
              y < 2 || y >= GOODIX581A_HEIGHT - 2)
            {
              img->data[idx] = 255;
            }
          else
            {
              gint32 val = (highpass[idx] - p5) * 255 / (p95 - p5);
              if (val < 0) val = 0;
              if (val > 255) val = 255;
              img->data[idx] = (guint8) (255 - val);
            }
        }
    }

  fp_dbg ("581a: Frame processed, reporting native 80x64 image captured for SIGFM!");
  goodix581a_dump_frame (img->data);
  return img;
}

static void
scan_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix581a *self = FPI_DEVICE_GOODIX581A (device);
  g_autoptr(GError) error = NULL;

  if (self->deactivating)
    {
      fpi_ssm_mark_completed (ssm);
      return;
    }
  if (!self->tls_session || !goodix_tls_session_is_ready (self->tls_session))
    {
      fpi_ssm_mark_failed (ssm,
                           fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                                     "581a session is not initialized"));
      return;
    }

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case SCAN_CALIBRATE:
      if (self->calibration_img)
        {
          fpi_ssm_next_state (ssm);
          return;
        }
      {
        GoodixTlsCalCacheParams cal_params = {
          .path = GOODIX581A_CAL_CACHE_PATH,
          .width = GOODIX581A_WIDTH,
          .height = GOODIX581A_HEIGHT,
        };
        g_autofree guint16 *cached = g_new (guint16, GOODIX581A_FRAME_SIZE);
        g_autoptr(GError) cache_err = NULL;

        if (goodix_tls_image_cal_cache_load (&cal_params, cached, &cache_err))
          {
            self->calibration_img = g_steal_pointer (&cached);
            fp_dbg ("581a loaded cached baseline from %s", cal_params.path);
            fpi_ssm_jump_to_state (ssm, SCAN_ARM_TOUCH);
            return;
          }
        g_clear_error (&cache_err);
      }
      fp_dbg ("581a: Reading ambient baseline...");
      start_capture (ssm, self->get_image_mode1,
                     sizeof (self->get_image_mode1));
      break;

    case SCAN_CALIBRATE_STASH:
      {
        GoodixTlsCalCacheParams cal_params = {
          .path = GOODIX581A_CAL_CACHE_PATH,
          .width = GOODIX581A_WIDTH,
          .height = GOODIX581A_HEIGHT,
        };
        g_autoptr(GError) save_err = NULL;

        g_free (self->calibration_img);
        self->calibration_img = g_malloc (sizeof (self->last_frame));
        memcpy (self->calibration_img, self->last_frame,
                sizeof (self->last_frame));
        if (!goodix_tls_image_cal_cache_save (&cal_params,
                                              self->calibration_img,
                                              &save_err))
          fp_dbg ("581a could not cache baseline %s: %s",
                  cal_params.path, save_err ? save_err->message : "unknown");
      }
      fp_dbg ("581a: Ambient baseline acquired successfully!");
      fpi_ssm_next_state (ssm);
      break;

    case SCAN_ARM_TOUCH:
      fp_dbg ("581a: Arming FDT touch detection...");
      start_command (ssm, 0x32, self->fdt_down, sizeof (self->fdt_down), 2);
      break;

    case SCAN_ARM_TOUCH_CHECK:
      if (!check_command_replies (self, 0x32, 2, NULL, NULL, &error))
        goto failure;
      fpi_ssm_next_state (ssm);
      break;

    case SCAN_CAPTURE:
      fp_dbg ("581a: Capturing Mode 5 image...");
      start_capture (ssm, self->get_image_mode5,
                     sizeof (self->get_image_mode5));
      break;

    case SCAN_PROCESS:
      {
        FpImage *img = process_frame (self);
#ifdef GOODIX581A_USE_TOUCH
        {
          g_autoptr(GError) touch_err = NULL;
          guint nfeats = 0;

          if (!img || !goodix_touch_attach_probe_u8 (img, &GOODIX_TOUCH_PROFILE_581A,
                                                     img->data, &nfeats, &touch_err))
            {
              fp_dbg ("581a goodix-touch retry (feats=%u%s%s)",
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
#endif /* GOODIX581A_USE_TOUCH */
        fpi_image_device_image_captured (FP_IMAGE_DEVICE (self), img);
        fpi_ssm_next_state (ssm);
        break;
      }

    case SCAN_AWAIT_UP:
      fp_dbg ("581a: Arming FDT finger release detection...");
      start_command (ssm, 0x34, self->fdt_up, sizeof (self->fdt_up), 2);
      break;

    case SCAN_AWAIT_UP_CHECK:
      if (!check_command_replies (self, 0x34, 2, NULL, NULL, &error))
        goto failure;
      /* Keep the ambient baseline across touches. */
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
  FpiDeviceGoodix581a *self = FPI_DEVICE_GOODIX581A (device);

  self->scan_ssm = NULL;
  if (error)
    fp_err ("581a scan failed: %s (code: %d)", error->message, error->code);
  else
    fp_dbg ("581a scan cycle successfully finished");
  if (self->deactivating)
    {
      fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), FALSE);
      fpi_image_device_deactivate_complete (FP_IMAGE_DEVICE (self), error);
    }
  else if (error)
    fpi_image_device_session_error (FP_IMAGE_DEVICE (self), error);
}

static void
start_scan (FpiDeviceGoodix581a *self)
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
  FpiDeviceGoodix581a *self = FPI_DEVICE_GOODIX581A (device);

  self->state = state;
  switch (state)
    {
    case FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_ON:
      start_scan (self);
      break;
    case FPI_IMAGE_DEVICE_STATE_INACTIVE:
    case FPI_IMAGE_DEVICE_STATE_ACTIVATING:
    case FPI_IMAGE_DEVICE_STATE_IDLE:
    case FPI_IMAGE_DEVICE_STATE_DEACTIVATING:
    case FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_OFF:
    case FPI_IMAGE_DEVICE_STATE_CAPTURE:
      break;
    }
}

static void
dev_deactivate (FpImageDevice *device)
{
  FpiDeviceGoodix581a *self = FPI_DEVICE_GOODIX581A (device);

  self->deactivating = TRUE;
  if (!self->scan_ssm)
    {
      g_clear_pointer (&self->calibration_img, g_free);
      fpi_image_device_deactivate_complete (device, NULL);
      return;
    }
  /* The scan SSM observes deactivating at the next frame boundary. */
}

static void
dev_cancel (FpDevice *device)
{
  fpi_image_device_deactivate (FP_IMAGE_DEVICE (device), TRUE);
}

static const FpIdEntry id_table[] = {
  { .vid = 0x27c6, .pid = 0x581a },
  { .vid = 0, .pid = 0, .driver_data = 0 },
};

static void
fpi_device_goodix581a_init (FpiDeviceGoodix581a *self)
{
  self->rx_buffer = g_byte_array_new ();
  self->state = FPI_IMAGE_DEVICE_STATE_INACTIVE;
  goodix581a_reset_payloads (self);
}

static void
fpi_device_goodix581a_finalize (GObject *object)
{
  FpiDeviceGoodix581a *self = FPI_DEVICE_GOODIX581A (object);

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  g_clear_object (&self->io_cancellable);
  g_clear_pointer (&self->rx_buffer, g_byte_array_unref);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  g_clear_pointer (&self->calibration_img, g_free);

  G_OBJECT_CLASS (fpi_device_goodix581a_parent_class)->finalize (object);
}

static void
fpi_device_goodix581a_class_init (FpiDeviceGoodix581aClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  FpDeviceClass *device_class = FP_DEVICE_CLASS (klass);
  FpImageDeviceClass *image_class = FP_IMAGE_DEVICE_CLASS (klass);

  object_class->finalize = fpi_device_goodix581a_finalize;

  device_class->id = FP_COMPONENT;
  device_class->full_name = "Goodix 27c6:581a (Xiaomi GM168)";
  device_class->type = FP_DEVICE_TYPE_USB;
  device_class->id_table = id_table;
#ifdef GOODIX581A_USE_TOUCH
  device_class->nr_enroll_stages = GOODIX_TOUCH_PROFILE_581A.enroll_max_frames;
#else
  device_class->nr_enroll_stages = 20;
#endif /* GOODIX581A_USE_TOUCH */
  device_class->scan_type = FP_SCAN_TYPE_PRESS;

  image_class->bz3_threshold = 24;
#ifdef GOODIX581A_USE_TOUCH
  image_class->algorithm = FPI_PRINT_GOODIX_TOUCH;
#elif defined(HAVE_SIGFM)
  image_class->algorithm = FPI_PRINT_SIGFM;
#endif /* GOODIX581A_USE_TOUCH / HAVE_SIGFM */
  image_class->img_width = GOODIX581A_WIDTH;
  image_class->img_height = GOODIX581A_HEIGHT;

  image_class->img_open = dev_open;
  image_class->img_close = dev_close;
  image_class->activate = dev_activate;
  image_class->change_state = dev_change_state;
  image_class->deactivate = dev_deactivate;
  device_class->cancel = dev_cancel;

  fpi_device_class_auto_initialize_features (device_class);
}
