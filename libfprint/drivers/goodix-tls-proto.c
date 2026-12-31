/*
 * Goodix host-TLS sensor family - plaintext command-container protocol.
 *
 * Shared framing extracted from the GF3206 (goodix55a2) driver so the other
 * Goodix host-TLS profiles can reuse byte-identical packing/parsing. Behavior
 * is pinned by tests/test-goodix55a2.c golden vectors.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "goodix-tls-proto.h"

#include "fpi-byte-utils.h"
#include "fpi-device.h"

#include <string.h>

static guint8
sum8 (const guint8 *data,
      gsize         length)
{
  guint sum = 0;

  for (gsize i = 0; i < length; i++)
    sum += data[i];

  return sum & 0xff;
}

static void
pad64 (GByteArray *packet)
{
  gsize padded = (packet->len + 63) & ~((gsize) 63);
  gsize old_length = packet->len;

  g_byte_array_set_size (packet, padded);
  memset (packet->data + old_length, 0, padded - old_length);
}

GByteArray *
goodix_tls_build_command (guint8        command,
                          const guint8 *payload,
                          gsize         payload_len)
{
  g_autoptr(GByteArray) inner = NULL;
  GByteArray *packet;
  guint8 header[4];
  guint8 checksum;

  g_return_val_if_fail (payload_len <= G_MAXUINT16 - 1, NULL);
  g_return_val_if_fail (payload != NULL || payload_len == 0, NULL);

  inner = g_byte_array_sized_new (payload_len + 4);
  g_byte_array_append (inner, &command, 1);
  header[0] = (payload_len + 1) & 0xff;
  header[1] = (payload_len + 1) >> 8;
  g_byte_array_append (inner, header, 2);
  g_byte_array_append (inner, payload, payload_len);
  checksum = (0xaa - sum8 (inner->data, inner->len)) & 0xff;
  g_byte_array_append (inner, &checksum, 1);

  header[0] = GOODIX_TLS_PACK_COMMAND;
  header[1] = inner->len & 0xff;
  header[2] = inner->len >> 8;
  header[3] = sum8 (header, 3);

  packet = g_byte_array_sized_new (inner->len + sizeof (header) + 63);
  g_byte_array_append (packet, header, sizeof (header));
  g_byte_array_append (packet, inner->data, inner->len);
  pad64 (packet);

  return packet;
}

GByteArray *
goodix_tls_build_tls (const guint8 *payload,
                      gsize         payload_len)
{
  GByteArray *packet;
  guint8 header[4];

  g_return_val_if_fail (payload_len <= G_MAXUINT16, NULL);
  g_return_val_if_fail (payload != NULL || payload_len == 0, NULL);

  header[0] = GOODIX_TLS_PACK_TLS;
  header[1] = payload_len & 0xff;
  header[2] = payload_len >> 8;
  header[3] = sum8 (header, 3);

  packet = g_byte_array_sized_new (payload_len + sizeof (header) + 63);
  g_byte_array_append (packet, header, sizeof (header));
  g_byte_array_append (packet, payload, payload_len);
  pad64 (packet);

  return packet;
}

gboolean
goodix_tls_validate_container (const guint8 *data,
                               gsize         length,
                               guint8        expected_type,
                               GError      **error)
{
  guint16 payload_len;

  if (length < 4)
    goto invalid_length;
  if (data[0] != expected_type)
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                   "Unexpected Goodix container type 0x%02x (expected 0x%02x)",
                   data[0], expected_type);
      return FALSE;
    }
  if (sum8 (data, 3) != data[3])
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Invalid Goodix container header checksum");
      return FALSE;
    }

  payload_len = FP_READ_UINT16_LE (data + 1);
  if (length != (gsize) payload_len + 4)
    goto invalid_length;

  return TRUE;

invalid_length:
  g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
               "Invalid Goodix container length %" G_GSIZE_FORMAT, length);
  return FALSE;
}

gboolean
goodix_tls_parse_command_reply (const guint8  *data,
                                gsize          length,
                                guint8         expected_command,
                                const guint8 **payload,
                                gsize         *payload_len,
                                GError       **error)
{
  guint16 inner_len;

  if (length < 8)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Goodix command reply is too short");
      return FALSE;
    }
  if (!goodix_tls_validate_container (data, length,
                                      GOODIX_TLS_PACK_COMMAND, error))
    return FALSE;

  inner_len = FP_READ_UINT16_LE (data + 5);
  if (inner_len < 1 || (gsize) inner_len + 7 != length)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Invalid Goodix command reply length");
      return FALSE;
    }
  if (data[4] != expected_command)
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                   "Unexpected Goodix reply command 0x%02x (expected 0x%02x)",
                   data[4], expected_command);
      return FALSE;
    }
  if (sum8 (data + 4, inner_len + 3) != 0xaa)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Invalid Goodix command reply checksum");
      return FALSE;
    }

  if (payload)
    *payload = data + 7;
  if (payload_len)
    *payload_len = inner_len - 1;
  return TRUE;
}

gboolean
goodix_tls_parse_command_ack (const guint8 *data,
                              gsize         length,
                              guint8        acknowledged_command,
                              GError      **error)
{
  const guint8 *payload;
  gsize payload_len;

  if (!goodix_tls_parse_command_reply (data, length, 0xb0,
                                       &payload, &payload_len, error))
    return FALSE;

  /* Bit 1 is set before TLS is established; bit 0 marks a valid ACK. */
  if (payload_len != 2 || payload[0] != acknowledged_command ||
      !(payload[1] & 0x01))
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Invalid Goodix command acknowledgement");
      return FALSE;
    }

  return TRUE;
}

gboolean
goodix_tls_parse_tls_reply (const guint8  *data,
                            gsize          length,
                            const guint8 **payload,
                            gsize         *payload_len,
                            GError       **error)
{
  if (!goodix_tls_validate_container (data, length,
                                      GOODIX_TLS_PACK_TLS, error))
    return FALSE;

  *payload = data + 4;
  *payload_len = length - 4;
  return TRUE;
}

gboolean
goodix_tls_parse_image_reply (const guint8  *data,
                              gsize          length,
                              const guint8 **payload,
                              gsize         *payload_len,
                              GError       **error)
{
  if (!goodix_tls_validate_container (data, length,
                                      GOODIX_TLS_PACK_IMAGE, error))
    return FALSE;
  if (length <= GOODIX_TLS_IMAGE_HEADER_SIZE)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Goodix image reply is missing its extended header");
      return FALSE;
    }

  *payload = data + GOODIX_TLS_IMAGE_HEADER_SIZE;
  *payload_len = length - GOODIX_TLS_IMAGE_HEADER_SIZE;
  return TRUE;
}
