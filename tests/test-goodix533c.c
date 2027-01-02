/*
 * Goodix 27c6:533c profile / image-core golden tests
 *
 * Copyright (C) 2026 libfprint contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <glib.h>

#include "fp-device.h"
#include "drivers/goodix533c/goodix533c-profile.h"
#include "drivers/goodix-tls-image.h"
#include "drivers/goodix-tls-proto.h"

static void
pack_group (const guint16 *pixels, guint8 *packed)
{
  guint16 p0 = pixels[0] & 0xfff;
  guint16 p1 = pixels[1] & 0xfff;
  guint16 p2 = pixels[2] & 0xfff;
  guint16 p3 = pixels[3] & 0xfff;

  packed[0] = ((p1 & 0x0f) << 4) | (p0 >> 8);
  packed[1] = p0 & 0xff;
  packed[2] = p2 & 0xff;
  packed[3] = p1 >> 4;
  packed[4] = p3 >> 4;
  packed[5] = ((p2 >> 8) & 0x0f) | ((p3 & 0x0f) << 4);
}

static void
test_geometry_descriptor (void)
{
  g_assert_cmpuint (GOODIX533C_GEOMETRY.width, ==, 108);
  g_assert_cmpuint (GOODIX533C_GEOMETRY.height, ==, 88);
  g_assert_cmpuint (GOODIX533C_GEOMETRY.groups_per_row, ==, 27);
  g_assert_cmpuint (GOODIX533C_GEOMETRY.row_bytes, ==, 162);
  g_assert_cmpuint (GOODIX533C_GEOMETRY.wire_rows, ==, 88);
  g_assert_cmpuint (GOODIX533C_GEOMETRY.header_bytes, ==, 0);
  g_assert_cmpuint (GOODIX533C_GEOMETRY.trailer_bytes, ==, 0);
  g_assert_cmpuint (GOODIX533C_GEOMETRY.tail_pixel_count, ==, 0);
  g_assert_cmpuint (GOODIX533C_GEOMETRY.wire_orientation, ==,
                    GOODIX_TLS_GEOM_WIRE_ROW_MAJOR);
  g_assert_cmpuint (GOODIX533C_RAW_FRAME_SIZE, ==, 108 * 88 * 3 / 2);
  g_assert_cmpuint (GOODIX533C_FRAME_SIZE, ==, 108 * 88);
}

static void
test_unpack_roundtrip (void)
{
  guint8 packed[GOODIX533C_RAW_FRAME_SIZE];
  guint16 image[GOODIX533C_FRAME_SIZE];
  guint16 expected[GOODIX533C_FRAME_SIZE];
  g_autoptr (GError) error = NULL;

  for (guint i = 0; i < GOODIX533C_FRAME_SIZE; i++)
    expected[i] = (guint16) ((i * 37 + 11) & 0xfff);
  for (guint y = 0; y < GOODIX533C_HEIGHT; y++)
    for (guint x = 0; x < GOODIX533C_WIDTH; x += 4)
      pack_group (expected + y * GOODIX533C_WIDTH + x,
                  packed + y * 162 + (x / 4) * 6);

  memset (image, 0, sizeof (image));
  g_assert_true (goodix_tls_image_unpack_frame (&GOODIX533C_GEOMETRY, packed,
                                                sizeof (packed), image, &error));
  g_assert_no_error (error);
  g_assert_cmpmem (image, sizeof (image), expected, sizeof (expected));
}

static void
test_unpack_rejects_wrong_length (void)
{
  guint8 packed[10];
  guint16 image[GOODIX533C_FRAME_SIZE];
  g_autoptr (GError) error = NULL;

  memset (packed, 0, sizeof (packed));
  g_assert_false (goodix_tls_image_unpack_frame (&GOODIX533C_GEOMETRY, packed,
                                                 sizeof (packed), image,
                                                 &error));
  g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO);
}

static void
test_config_constants (void)
{
  /* Vendor-captured blob: first bytes and 0xa5a5 checksum fixup. */
  g_assert_cmpuint (goodix533c_config[0], ==, 0x40);
  g_assert_cmpuint (goodix533c_config[1], ==, 0x11);
  g_assert_cmpuint (sizeof (goodix533c_config), ==, 256);
  /* Last two bytes are the 0xa5a5 checksum (see goodix-tls-config). */
  g_assert_cmpuint (goodix533c_config[254], ==, 0x51);
  g_assert_cmpuint (goodix533c_config[255], ==, 0x13);
}

static void
test_psk_constants (void)
{
  guint8 expected[32];
  gchar *hex = g_strdup (GOODIX533C_PSK_HASH_HEX);

  for (guint i = 0; i < 32; i++)
    {
      guint8 hi = g_ascii_xdigit_value (hex[i * 2]);
      guint8 lo = g_ascii_xdigit_value (hex[i * 2 + 1]);
      expected[i] = (hi << 4) | lo;
    }
  g_assert_cmpmem (goodix533c_psk_hash, 32, expected, 32);
  for (guint i = 0; i < 32; i++)
    g_assert_cmpuint (goodix533c_psk_zero[i], ==, 0);
  g_assert_cmpuint (GOODIX533C_PSK_FLAGS, ==, 0xbb020001u);
}

static void
test_command_builder (void)
{
  /* 0x90 upload-config command: outer 0xa0, inner len = payload + 1. */
  static const guint8 payload[] = { 0x00, 0x00 };
  g_autoptr (GByteArray) packet =
    goodix_tls_build_command (0x90, payload, sizeof (payload));

  g_assert_cmpuint (packet->len, ==, 64);
  g_assert_cmpuint (packet->data[0], ==, 0xa0);
  g_assert_cmpuint (packet->data[4], ==, 0x90);
  g_assert_cmpuint (packet->data[5], ==, 3);
  g_assert_cmpuint (packet->data[6], ==, 0);
  /* Inner checksum: 0xaa - sum(cmd, len, payload). */
  g_assert_cmpuint (packet->data[9], ==, 0xaa - 0x90 - 3);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/goodix533c/geometry", test_geometry_descriptor);
  g_test_add_func ("/goodix533c/unpack-roundtrip", test_unpack_roundtrip);
  g_test_add_func ("/goodix533c/unpack-rejects-wrong-length",
                   test_unpack_rejects_wrong_length);
  g_test_add_func ("/goodix533c/config-constants", test_config_constants);
  g_test_add_func ("/goodix533c/psk-constants", test_psk_constants);
  g_test_add_func ("/goodix533c/command-builder", test_command_builder);

  return g_test_run ();
}
