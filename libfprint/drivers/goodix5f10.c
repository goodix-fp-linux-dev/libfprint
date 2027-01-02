/*
 * Goodix 27c6:5f10 (GF3206 "MilanG") driver.
 *
 * Port of the community goodixtls5f10 driver (PR #36) onto the shared
 * goodix-tls-* cores (proto, psk, session, image). The USB exchange,
 * TLS pump and open sequence follow goodix5f10.c; the activation
 * sequence (double reset, FDT warm-up, fatal config-upload check),
 * adaptive FDT thresholds, transposed 176x54 decode and the
 * flat-field/high-pass +/-2-sigma process_raw follow the original
 * goodix5f10.c/goodix5xx.c. SIGFM is selected only under
 * HAVE_SIGFM (-Dsigfm=enabled); otherwise NBIS is used.
 *
 * UNVALIDATED ON HARDWARE: no 5f10 device or capture exists in
 * this tree. All constants are carried over from PR #36.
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
#define FP_COMPONENT "goodix5f10"

#include "drivers_api.h"
#include "goodix5f10.h"
#include "goodix5f10-profile.h"
#include "goodix-tls-image.h"
#include "goodix-tls-proto.h"
#include "goodix-tls-psk.h"
#include "goodix-tls-session.h"
#ifdef GOODIX5F10_USE_TOUCH
#include "goodix-touch/goodix-touch-driver.h"
#endif /* GOODIX5F10_USE_TOUCH */

#include "fpi-assembling.h"
#include "fpi-byte-utils.h"
#include "fpi-device.h"
#include "fpi-log.h"
#include "fp-image-device-private.h"

#include <string.h>
#include <math.h>

#define GOODIX5F10_MAX_TRANSFER 32768
#define GOODIX5F10_USB_TIMEOUT 3000
#define GOODIX5F10_PPMM (500.0 / 25.4)

/* TLS PSK: all-zero, as in the original (the TLS server zeroed the
 * PSK). goodix5f10_psk_0 is only the preset-PSK reference checked
 * at activation. No PSK file support (dropped: original had none). */
static const guint8 zero_psk[GOODIX5F10_PSK_LEN] = { 0 };

typedef struct
{
  GByteArray *packet;
  gsize       write_offset;
  guint       reply_count;
  guint       replies_received;
} Goodix5f10Exchange;

#define GOODIX5F10_CAL_CACHE_PATH "/var/lib/fprint/goodix5f10-calibration.bin"

struct _FpiDeviceGoodix5f10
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
  guint8 tls_psk[GOODIX5F10_PSK_LEN];

  /* Empty-frame calibration captured in fdt_up mode. */
  guint16 calibration_img[GOODIX5F10_FRAME_SIZE];
  gboolean calibration_valid;

  guint16 last_frame[GOODIX5F10_FRAME_SIZE];

  guint8 fdt_cells[32];
  guint n_fdt_cells;
  gboolean fdt_have;
};

G_DECLARE_FINAL_TYPE (FpiDeviceGoodix5f10, fpi_device_goodix5f10, FPI,
                      DEVICE_GOODIX5F10, FpImageDevice)
G_DEFINE_TYPE (FpiDeviceGoodix5f10, fpi_device_goodix5f10,
               FP_TYPE_IMAGE_DEVICE)


static const guint8 zero_payload[] = { 0x00, 0x00 };
static const guint8 firmware_payload[] = { 0x00, 0x00 };
static const guint8 capture_payload[] = { 0x01, 0x00 };
static const guint8 nav0_payload[] = { 0x01, 0x00 };
static const guint8 query_mcu_payload[] = { 0x55, 0x00 };
static const guint8 nop_payload[] = { 0x00, 0x00, 0x00, 0x00 };


static void exchange_free (Goodix5f10Exchange *exchange)
{
  g_clear_pointer (&exchange->packet, g_byte_array_unref);
  g_free (exchange);
}

static GCancellable *
transfer_cancellable (FpiDeviceGoodix5f10 *self)
{
  return self->io_cancellable;
}

static void exchange_read_more (FpiSsm *ssm);

static gboolean
exchange_consume_reply (FpiSsm *ssm)
{
  FpiDeviceGoodix5f10 *self = FPI_DEVICE_GOODIX5F10 (fpi_ssm_get_device (ssm));
  Goodix5f10Exchange *exchange = fpi_ssm_get_data (ssm);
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
  if (packet_len > GOODIX5F10_MAX_TRANSFER)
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
          fp_warn ("5f10: discarding %u unexpected bytes after reply",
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
  FpiDeviceGoodix5f10 *self = FPI_DEVICE_GOODIX5F10 (device);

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
  FpiDeviceGoodix5f10 *self = FPI_DEVICE_GOODIX5F10 (fpi_ssm_get_device (ssm));
  FpiUsbTransfer *transfer;

  if (exchange_consume_reply (ssm))
    return;

  transfer = fpi_usb_transfer_new (FP_DEVICE (self));
  fpi_usb_transfer_fill_bulk (transfer, self->bulk_in,
                              GOODIX5F10_MAX_TRANSFER);
  transfer->ssm = ssm;
  transfer->short_is_error = FALSE;
  fpi_usb_transfer_submit (transfer, GOODIX5F10_USB_TIMEOUT,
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
  Goodix5f10Exchange *exchange = fpi_ssm_get_data (ssm);

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case EXCHANGE_WRITE:
      {
        FpiUsbTransfer *transfer = fpi_usb_transfer_new (device);
        gsize length = MIN ((gsize) 64, exchange->packet->len);

        fpi_usb_transfer_fill_bulk_full (
          transfer, FPI_DEVICE_GOODIX5F10 (device)->bulk_out,
          g_memdup2 (exchange->packet->data, length), length, g_free);
        transfer->ssm = ssm;
        transfer->short_is_error = TRUE;
        fpi_usb_transfer_submit (transfer, GOODIX5F10_USB_TIMEOUT,
                                 transfer_cancellable (
                                   FPI_DEVICE_GOODIX5F10 (device)),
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
  FpiDeviceGoodix5f10 *self =
    FPI_DEVICE_GOODIX5F10 (fpi_ssm_get_device (parent));
  Goodix5f10Exchange *exchange = g_new0 (Goodix5f10Exchange, 1);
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
check_command_replies (FpiDeviceGoodix5f10 *self,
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

/* FDT wire payloads. fdt_mode is sent verbatim to 0x36 (leading
 * 0x0d selector included); 0x32/0x34 prepend 0x0c/0x0e in place of
 * the template's first byte (0x01), as in the original send helpers.
 * With fdt_adaptive, the [0x80, value] cells are recomputed from the
 * live fdt-mode baseline (baseline >> 1); the seed values are a
 * cold-start estimate. */
static GByteArray *
build_fdt_payload (guint8 first_byte, const guint8 *tmpl, gsize tmpl_len)
{
  GByteArray *payload = g_byte_array_new ();
  g_byte_array_append (payload, tmpl, tmpl_len);
  payload->data[0] = first_byte;
  return payload;
}

static GByteArray *
build_adaptive_fdt_payload (FpiDeviceGoodix5f10 *self, guint8 first_byte,
                            const guint8 *tmpl, gsize tmpl_len)
{
  GByteArray *payload;
  gsize start = 0;
  guint k = 0;

  if (!self->fdt_have)
    return build_fdt_payload (first_byte, tmpl, tmpl_len);
  payload = build_fdt_payload (first_byte, tmpl, tmpl_len);
  while (start < payload->len && payload->data[start] != 0x80)
    start++;
  for (gsize i = start; i + 1 < payload->len && k < self->n_fdt_cells; i += 2)
    {
      if (payload->data[i] != 0x80)
        break;
      payload->data[i + 1] = self->fdt_cells[k++];
    }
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
  OPEN_RESET2_SEND,
  OPEN_RESET2_CHECK,
  OPEN_CONFIG_SEND,
  OPEN_CONFIG_CHECK,
  OPEN_POWERDOWN_SEND,
  OPEN_POWERDOWN_CHECK,
  OPEN_FDT_WARM_MODE_1,
  OPEN_FDT_WARM_UP_1,
  OPEN_FDT_WARM_MODE_2,
  OPEN_FDT_WARM_UP_2,
  OPEN_TLS_PREPARE,
  OPEN_TLS_CONNECT_SEND,
  OPEN_TLS_CONNECT_PROCESS,
  OPEN_TLS_FINISH_PROCESS,
  OPEN_TLS_SETTLE,
  OPEN_NUM_STATES,
};

static gboolean
check_firmware (FpiDeviceGoodix5f10 *self,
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
                           "5f10 firmware response is empty");
      return FALSE;
    }

  firmware = g_strndup ((const char *) payload, payload_len);
  if (!g_str_has_prefix (firmware, GOODIX5F10_FIRMWARE_VERSION))
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                   "Invalid 5f10 firmware: \"%s\"", firmware);
      return FALSE;
    }
  fp_dbg ("5f10 firmware: %s", firmware);
  return TRUE;
}

static gboolean
check_psk_read (FpiDeviceGoodix5f10 *self,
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
   * (original goodix_receive_preset_psk_read). Flags/length/PSK are
   * enforced, as in the original check_preset_psk_read. */
  if (payload_len < 1 + 8 || payload[0] != 0x00)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "5f10 preset PSK read failed");
      return FALSE;
    }
  flags = FP_READ_UINT32_LE (payload + 1);
  length = FP_READ_UINT32_LE (payload + 5);
  if (flags != GOODIX5F10_PSK_FLAGS)
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                   "Invalid 5f10 PSK flags: 0x%08x", flags);
      return FALSE;
    }
  if (length != GOODIX5F10_PSK_LEN ||
      payload_len != 1 + 8 + length ||
      memcmp (payload + 9, goodix5f10_psk_0, GOODIX5F10_PSK_LEN) != 0)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Invalid 5f10 PSK");
      return FALSE;
    }
  return TRUE;
}

static void
open_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix5f10 *self = FPI_DEVICE_GOODIX5F10 (device);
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
        /* Preset-PSK read (survey: GOODIX_5f10_PSK_FLAGS, length 0). */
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
                                 "5f10 reset failed");
            goto failure;
          }
        if (FP_READ_UINT16_LE (payload + 1) != GOODIX5F10_RESET_NUMBER)
          {
            g_set_error (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                         "Invalid 5f10 reset number: %u",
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

    case OPEN_RESET2_SEND:
      {
        guint8 reset_payload[] = { 0x05, 0x14 };
        start_command (ssm, 0xa2, reset_payload, sizeof (reset_payload), 2);
      }
      break;

    case OPEN_RESET2_CHECK:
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
                                 "5f10 second reset failed");
            goto failure;
          }
        if (FP_READ_UINT16_LE (payload + 1) != GOODIX5F10_RESET_NUMBER)
          {
            g_set_error (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                         "Invalid 5f10 reset number: %u",
                         FP_READ_UINT16_LE (payload + 1));
            goto failure;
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
        /* Original check_config_upload_5f10: only status 0x01 means
         * accepted; 0x00 is fatal. */
        if (payload_len == 0 || payload[0] != 0x01)
          {
            g_set_error_literal (&error, FP_DEVICE_ERROR,
                                 FP_DEVICE_ERROR_PROTO,
                                 "5f10 config upload rejected by sensor");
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
                                 "5f10 powerdown scan frequency failed");
            goto failure;
          }
      }
      fpi_ssm_next_state (ssm);
      break;

    case OPEN_FDT_WARM_MODE_1:
    case OPEN_FDT_WARM_MODE_2:
      {
        g_autoptr(GByteArray) payload = build_fdt_payload (
          0x0d, goodix5f10_fdt_mode, sizeof (goodix5f10_fdt_mode));
        start_command (ssm, 0x36, payload->data, payload->len, 2);
      }
      break;

    case OPEN_FDT_WARM_UP_1:
    case OPEN_FDT_WARM_UP_2:
      {
        g_autoptr(GByteArray) payload = build_fdt_payload (
          0x0e, goodix5f10_fdt_up, sizeof (goodix5f10_fdt_up));
        start_command (ssm, 0x34, payload->data, payload->len, 2);
      }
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
                                 "Invalid 5f10 TLS connect reply count");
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
                                   "5f10 TLS produced no server flight");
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
                                 "Invalid 5f10 TLS handshake reply count");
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
                                 "5f10 TLS handshake did not complete");
            goto failure;
          }

        server_flight = goodix_tls_session_drain (self->tls_session,
                                                  &error);
        if (!server_flight || server_flight->len == 0)
          {
            if (!error)
              g_set_error_literal (&error, FP_DEVICE_ERROR,
                                   FP_DEVICE_ERROR_PROTO,
                                   "5f10 TLS produced no final flight");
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

static void release_interface (FpiDeviceGoodix5f10 *self, GError **error);

static void
open_complete (FpiSsm *ssm, FpDevice *device, GError *error)
{
  FpiDeviceGoodix5f10 *self = FPI_DEVICE_GOODIX5F10 (device);

  if (error)
    release_interface (self, NULL);

  fpi_image_device_open_complete (FP_IMAGE_DEVICE (self), error);
}

static gboolean
claim_and_validate_interface (FpiDeviceGoodix5f10 *self,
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

      interface_number = GOODIX5F10_INTERFACE;
      found = TRUE;
      break;
    }

  if (!found)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR,
                           FP_DEVICE_ERROR_NOT_SUPPORTED,
                           "5f10 USB interface or bulk endpoints are missing");
      return FALSE;
    }

  if (!g_usb_device_claim_interface (usb, GOODIX5F10_INTERFACE, 0, error))
    return FALSE;
  self->interface_number = GOODIX5F10_INTERFACE;
  self->bulk_in = GOODIX5F10_EP_IN;
  self->bulk_out = GOODIX5F10_EP_OUT;
  self->claimed = TRUE;
  return TRUE;
}

static void release_interface (FpiDeviceGoodix5f10 *self, GError **error)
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
  FpiDeviceGoodix5f10 *self = FPI_DEVICE_GOODIX5F10 (device);
  g_autoptr(GError) error = NULL;
  memcpy (self->tls_psk, zero_psk, sizeof (self->tls_psk));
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
  FpiDeviceGoodix5f10 *self = FPI_DEVICE_GOODIX5F10 (device);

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
  FpiDeviceGoodix5f10 *self = FPI_DEVICE_GOODIX5F10 (device);

  /* Press-and-hold after activation; TLS is established once, in
   * open. */
  self->deactivating = FALSE;
  g_clear_object (&self->io_cancellable);
  self->io_cancellable = g_cancellable_new ();
  fpi_image_device_activate_complete (device, NULL);
}

static void
dev_deactivate (FpImageDevice *device)
{
  FpiDeviceGoodix5f10 *self = FPI_DEVICE_GOODIX5F10 (device);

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
  FpiDeviceGoodix5f10 *self = FPI_DEVICE_GOODIX5F10 (device);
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
          GOODIX5F10_RAW_FRAME_SIZE);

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

        while (plaintext->len < GOODIX5F10_RAW_FRAME_SIZE)
          {
            guint8 buffer[GOODIX5F10_RAW_FRAME_SIZE];
            gssize length = goodix_tls_session_read (
              self->tls_session, buffer,
              GOODIX5F10_RAW_FRAME_SIZE - plaintext->len, &error);

            if (length > 0)
              {
                g_byte_array_append (plaintext, buffer, length);
                continue;
              }

            if (length == 0)
              {
                g_set_error_literal (&error, FP_DEVICE_ERROR,
                                     FP_DEVICE_ERROR_PROTO,
                                     "Incomplete 5f10 TLS image record");
                goto capture_failure;
              }

            goto capture_failure;
          }

        if (!goodix_tls_image_unpack_frame (&GOODIX5F10_GEOMETRY,
                                            plaintext->data,
                                            GOODIX5F10_PACKED_SIZE,
                                            self->last_frame, &error))
          goto capture_failure;

        fpi_ssm_mark_completed (ssm);
        break;
      }

    invalid_capture:
      g_set_error_literal (&error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Invalid 5f10 capture reply count");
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

/* ---- image pipeline: ported from goodix5f10.c process_raw_5f10 ---- */

static void
box_blur (const gfloat *src, gfloat *dst, guint w, guint h, int r)
{
  gfloat *tmp = g_malloc (w * h * sizeof (gfloat));

  for (guint y = 0; y < h; ++y)
    for (guint x = 0; x < w; ++x)
      {
        gfloat acc = 0; int cnt = 0;
        for (int dx = -r; dx <= r; ++dx)
          {
            int xx = (int) x + dx;
            if (xx < 0) xx = 0; else if (xx >= (int) w) xx = w - 1;
            acc += src[y * w + xx]; cnt++;
          }
        tmp[y * w + x] = acc / cnt;
      }
  for (guint y = 0; y < h; ++y)
    for (guint x = 0; x < w; ++x)
      {
        gfloat acc = 0; int cnt = 0;
        for (int dy = -r; dy <= r; ++dy)
          {
            int yy = (int) y + dy;
            if (yy < 0) yy = 0; else if (yy >= (int) h) yy = h - 1;
            acc += tmp[yy * w + x]; cnt++;
          }
        dst[y * w + x] = acc / cnt;
      }
  g_free (tmp);
}

/* Flat-field by division, high-pass (radius-3 box blur subtraction),
 * then +/-2-sigma contrast stretch. Flat-fielding uses the shared
 * goodix_tls_image_flat_field_fit on the u16 frames would need a
 * gain/baseline pair the original does not have, so the division
 * form is kept verbatim; the stretch mirrors
 * goodix_tls_image_percentile_stretch's linear remap. */
static FpImage *
process_raw_5f10 (const guint16 *raw, const guint16 *calib, guint w, guint h)
{
  const guint n = w * h;
  gfloat *flat = g_malloc (n * sizeof (gfloat));
  gfloat *lp = g_malloc (n * sizeof (gfloat));
  gdouble sum = 0, sum2 = 0;

  for (guint i = 0; i < n; ++i)
    flat[i] = (gfloat) raw[i] / MAX (calib[i], 1);

  box_blur (flat, lp, w, h, 3);

  for (guint i = 0; i < n; ++i)
    {
      flat[i] -= lp[i];
      sum += flat[i];
      sum2 += (gdouble) flat[i] * flat[i];
    }
  g_free (lp);

  {
    gdouble mean = sum / n;
    gdouble var = sum2 / n - mean * mean;
    gdouble sd = var > 0 ? sqrt (var) : 1.0;
    gdouble lo = mean - 2.0 * sd, hi = mean + 2.0 * sd;
    FpImage *img;

    if (hi <= lo)
      hi = lo + 1.0;

    img = fp_image_new (w, h);
    img->flags |= FPI_IMAGE_PARTIAL;
    for (guint i = 0; i < n; ++i)
      {
        gdouble t = (flat[i] - lo) * 255.0 / (hi - lo);
        img->data[i] = t < 0 ? 0 : (t > 255 ? 255 : (guint8) t);
      }
    g_free (flat);
    return img;
  }
}

static FpImage *
process_frame (FpiDeviceGoodix5f10 *self)
{
  FpImage *img = process_raw_5f10 (self->last_frame,
                                  self->calibration_valid ?
                                    self->calibration_img : self->last_frame,
                                  GOODIX5F10_WIDTH, GOODIX5F10_HEIGHT);
  img->ppmm = GOODIX5F10_PPMM;
  return img;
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
  SCAN_FDT_UP_DONE,
  SCAN_DONE,
  SCAN_NUM_STATES,
};

static void
scan_run_state (FpiSsm *ssm, FpDevice *device)
{
  FpiDeviceGoodix5f10 *self = FPI_DEVICE_GOODIX5F10 (device);
  g_autoptr(GError) error = NULL;

  if (self->deactivating)
    {
      fpi_ssm_mark_completed (ssm);
      return;
    }

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case SCAN_QUERY_MCU:
      /* Re-prime adaptive thresholds each scan. */
      self->fdt_have = FALSE;
      self->n_fdt_cells = 0;
      start_command (ssm, 0xae, query_mcu_payload,
                     sizeof (query_mcu_payload), 2);
      break;

    case SCAN_FDT_MODE:
      {
        g_autoptr(GByteArray) payload = build_fdt_payload (
          0x0d, goodix5f10_fdt_mode, sizeof (goodix5f10_fdt_mode));
        start_command (ssm, 0x36, payload->data, payload->len, 2);
      }
      break;

    case SCAN_FDT_MODE_CHECK:
      {
        const guint8 *payload;
        gsize payload_len;

        if (!check_command_replies (self, 0x36, 2, &payload, &payload_len,
                                    &error))
          goto failure;
        /* fdt-mode reply: 4-byte header + N LE 16-bit zone baselines.
         * Threshold cells are baseline >> 1. */
        if (payload_len >= 6)
          {
            guint n = 0;
            for (guint i = 4; i + 1 < payload_len &&
                   n < G_N_ELEMENTS (self->fdt_cells); i += 2)
              {
                guint16 b = payload[i] | (payload[i + 1] << 8);
                self->fdt_cells[n++] = (b >> 1) & 0xff;
              }
            self->n_fdt_cells = n;
            self->fdt_have = n > 0;
          }
      }
      fpi_ssm_next_state (ssm);
      break;

    case SCAN_FDT_UP:
      {
        g_autoptr(GByteArray) payload = build_adaptive_fdt_payload (
          self, 0x0e, goodix5f10_fdt_up, sizeof (goodix5f10_fdt_up));
        start_command (ssm, 0x34, payload->data, payload->len, 2);
      }
      break;

    case SCAN_NAV0:
      start_command (ssm, 0x50, nav0_payload, sizeof (nav0_payload), 2);
      break;

    case SCAN_CALIBRATE_CAPTURE:
      {
        GoodixTlsCalCacheParams cal_params = {
          .path = GOODIX5F10_CAL_CACHE_PATH,
          .width = GOODIX5F10_WIDTH,
          .height = GOODIX5F10_HEIGHT,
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
            fp_dbg ("5f10 loaded cached baseline from %s", cal_params.path);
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
          .path = GOODIX5F10_CAL_CACHE_PATH,
          .width = GOODIX5F10_WIDTH,
          .height = GOODIX5F10_HEIGHT,
        };
        g_autoptr(GError) save_err = NULL;

        memcpy (self->calibration_img, self->last_frame,
                sizeof (self->calibration_img));
        self->calibration_valid = TRUE;
        if (!goodix_tls_image_cal_cache_save (&cal_params,
                                              self->calibration_img,
                                              &save_err))
          fp_dbg ("5f10 could not cache baseline %s: %s",
                  cal_params.path, save_err ? save_err->message : "unknown");
      }
      fpi_ssm_next_state (ssm);
      break;

    case SCAN_FDT_DOWN:
      {
        g_autoptr(GByteArray) payload = build_adaptive_fdt_payload (
          self, 0x0c, goodix5f10_fdt_down, sizeof (goodix5f10_fdt_down));
        start_command (ssm, 0x32, payload->data, payload->len, 2);
      }
      break;

    case SCAN_GET_IMG:
      fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), TRUE);
      start_capture (ssm);
      break;

    case SCAN_FDT_UP_DONE:
      {
        g_autoptr(GByteArray) payload = build_adaptive_fdt_payload (
          self, 0x0e, goodix5f10_fdt_up, sizeof (goodix5f10_fdt_up));
        start_command (ssm, 0x34, payload->data, payload->len, 2);
      }
      break;

    case SCAN_DONE:
      {
        FpImage *img = process_frame (self);
        fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), FALSE);
#ifdef GOODIX5F10_USE_TOUCH
        {
          g_autoptr(GError) touch_err = NULL;
          guint nfeats = 0;

          if (!img || !goodix_touch_attach_probe_u8 (img, &GOODIX_TOUCH_PROFILE_5F10,
                                                     img->data, &nfeats, &touch_err))
            {
              fp_dbg ("5f10 goodix-touch retry (feats=%u%s%s)",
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
#endif /* GOODIX5F10_USE_TOUCH */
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
  FpiDeviceGoodix5f10 *self = FPI_DEVICE_GOODIX5F10 (device);

  self->scan_ssm = NULL;
  if (error)
    fp_err ("5f10 scan failed: %s", error->message);
  if (self->deactivating)
    {
      fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (self), FALSE);
      fpi_image_device_deactivate_complete (FP_IMAGE_DEVICE (self), error);
    }
  else if (error)
    fpi_image_device_session_error (FP_IMAGE_DEVICE (self), error);
}

static void
start_scan (FpiDeviceGoodix5f10 *self)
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
  FpiDeviceGoodix5f10 *self = FPI_DEVICE_GOODIX5F10 (device);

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
  { .vid = 0x27c6, .pid = 0x5f10 },
  { .vid = 0, .pid = 0, .driver_data = 0 },
};

static void
fpi_device_goodix5f10_init (FpiDeviceGoodix5f10 *self)
{
  self->rx_buffer = g_byte_array_new ();
  self->config = g_byte_array_new ();
  g_byte_array_append (self->config, goodix5f10_config,
                       sizeof (goodix5f10_config));
  self->state = FPI_IMAGE_DEVICE_STATE_INACTIVE;
}

static void
fpi_device_goodix5f10_finalize (GObject *object)
{
  FpiDeviceGoodix5f10 *self = FPI_DEVICE_GOODIX5F10 (object);

  g_clear_pointer (&self->tls_session, goodix_tls_session_free);
  g_clear_object (&self->io_cancellable);
  g_clear_pointer (&self->rx_buffer, g_byte_array_unref);
  g_clear_pointer (&self->last_replies, g_ptr_array_unref);
  g_clear_pointer (&self->config, g_byte_array_unref);

  G_OBJECT_CLASS (fpi_device_goodix5f10_parent_class)->finalize (object);
}

static void
fpi_device_goodix5f10_class_init (FpiDeviceGoodix5f10Class *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  FpDeviceClass *device_class = FP_DEVICE_CLASS (klass);
  FpImageDeviceClass *image_class = FP_IMAGE_DEVICE_CLASS (klass);

  object_class->finalize = fpi_device_goodix5f10_finalize;

  device_class->id = FP_COMPONENT;
  device_class->full_name = "Goodix 27c6:5f10 (GF3206)";
  device_class->type = FP_DEVICE_TYPE_USB;
  device_class->id_table = id_table;
#ifdef GOODIX5F10_USE_TOUCH
  device_class->nr_enroll_stages = GOODIX_TOUCH_PROFILE_5F10.enroll_max_frames;
#else
  device_class->nr_enroll_stages = 20;
#endif /* GOODIX5F10_USE_TOUCH */
  device_class->scan_type = FP_SCAN_TYPE_PRESS;

  image_class->bz3_threshold = 24;
#ifdef GOODIX5F10_USE_TOUCH
  image_class->algorithm = FPI_PRINT_GOODIX_TOUCH;
#elif defined(HAVE_SIGFM)
  image_class->algorithm = FPI_PRINT_SIGFM;
#endif /* GOODIX5F10_USE_TOUCH / HAVE_SIGFM */
  image_class->img_width = GOODIX5F10_WIDTH;
  image_class->img_height = GOODIX5F10_HEIGHT;

  image_class->img_open = dev_open;
  image_class->img_close = dev_close;
  image_class->activate = dev_activate;
  image_class->change_state = dev_change_state;
  image_class->deactivate = dev_deactivate;
  device_class->cancel = dev_cancel;

  fpi_device_class_auto_initialize_features (device_class);
}
