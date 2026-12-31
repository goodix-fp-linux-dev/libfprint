/*
 * Goodix 27c6:5e0a pure helper tests: blocked wire frame re-basing +
 * geometry unpack, profile constants, PSK/config/FDT tables.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <glib.h>

#include "drivers/goodix5e0a.h"
#include "drivers/goodix-tls-image.h"
#include "drivers/goodix-tls-psk.h"
#include "drivers/goodix-tls-proto.h"
#include "fp-device.h"
#include "fpi-byte-utils.h"

/* Pack four 12-bit pixels into one 6-byte group, inverse of
 * goodix_tls_image_unpack_group. */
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

/* Build a wire frame from a row-major 64x80 pixel array: 80 blocks of
 * 132 bytes, 96 packed bytes per block, 36 bytes of distinct padding
 * that must be ignored, plus a 4-byte footer. */
static void
pack_wire_frame (const guint16 *pixels, guint8 *wire)
{
  for (guint block = 0; block < GOODIX5E0A_FRAME_BLOCKS; block++)
    {
      guint8 *dst = wire + (gsize) block * GOODIX5E0A_BLOCK_BYTES;
      memset (dst, 0xa5, GOODIX5E0A_BLOCK_BYTES);
      for (guint g = 0; g < 16; g++)
        pack_group (pixels + (gsize) block * 64 + g * 4, dst + g * 6);
    }
  memset (wire + GOODIX5E0A_FRAME_BLOCKS * GOODIX5E0A_BLOCK_BYTES,
          0x5a, 4);
}

/* Mirror of the driver's wire re-base + unpack, in test form. */
static gboolean
unpack_wire (const guint8 *wire, gsize wire_len, guint16 *frame, GError **error)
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

static void
test_wire_unpack_roundtrip (void)
{
  g_autofree guint8 *wire = g_malloc (GOODIX5E0A_FRAME_WIRE_BYTES);
  g_autofree guint16 *expected = g_new (guint16, GOODIX5E0A_FRAME_SIZE);
  g_autofree guint16 *actual = g_new0 (guint16, GOODIX5E0A_FRAME_SIZE);
  g_autoptr(GError) error = NULL;

  for (guint i = 0; i < GOODIX5E0A_FRAME_SIZE; i++)
    expected[i] = (guint16) ((i * 37 + 11) & 0xfff);

  pack_wire_frame (expected, wire);
  g_assert_true (unpack_wire (wire, GOODIX5E0A_FRAME_WIRE_BYTES,
                              actual, &error));
  g_assert_cmpmem (actual, sizeof (guint16) * GOODIX5E0A_FRAME_SIZE,
                   expected, sizeof (guint16) * GOODIX5E0A_FRAME_SIZE);

  /* Short wire frames are rejected. */
  g_assert_false (unpack_wire (wire, GOODIX5E0A_FRAME_WIRE_BYTES - 1,
                               actual, &error));
  g_assert_nonnull (error);
}

static void
test_geometry_descriptor (void)
{
  g_assert_cmpuint (GOODIX5E0A_GEOMETRY.width, ==, GOODIX5E0A_WIDTH);
  g_assert_cmpuint (GOODIX5E0A_GEOMETRY.height, ==, GOODIX5E0A_HEIGHT);
  g_assert_cmpuint (GOODIX5E0A_GEOMETRY.groups_per_row, ==, 16);
  g_assert_cmpuint (GOODIX5E0A_GEOMETRY.row_bytes, ==, 96);
  g_assert_cmpuint (GOODIX5E0A_GEOMETRY.wire_rows, ==, 80);
  g_assert_cmpuint (GOODIX5E0A_GEOMETRY.packed_group_bytes, ==, 6);
  g_assert_cmpuint (GOODIX5E0A_GEOMETRY.pixels_per_group, ==, 4);
  g_assert_cmpuint (GOODIX5E0A_GEOMETRY.tail_pixel_count, ==, 0);
  g_assert_cmpuint (GOODIX5E0A_GEOMETRY.header_bytes, ==, 0);
  g_assert_cmpuint (GOODIX5E0A_GEOMETRY.trailer_bytes, ==, 0);
  g_assert_cmpuint (GOODIX5E0A_GEOMETRY.wire_orientation, ==,
                    GOODIX_TLS_GEOM_WIRE_ROW_MAJOR);
  g_assert_cmpuint (GOODIX5E0A_ACT_BYTES, ==, GOODIX5E0A_FRAME_SIZE / 4 * 6);
  g_assert_cmpuint (GOODIX5E0A_FRAME_WIRE_BYTES, ==, 10564);
  g_assert_cmpuint (GOODIX5E0A_SCALED_WIDTH, ==, 128);
  g_assert_cmpuint (GOODIX5E0A_SCALED_HEIGHT, ==, 160);
  g_assert_cmpuint (GOODIX5E0A_FRAMES_PER_TOUCH, ==, 3);
  g_assert_cmpuint (GOODIX5E0A_ENROLL_MIN_MINUTIAE, ==, 12);
  /* Best-of-N is this driver's historical behaviour: default on. */
  g_assert_cmpuint (GOODIX5E0A_BEST_OF_N, ==, 1);
}

static void
test_profile_constants (void)
{
  static const guint8 expected_psk[GOODIX5E0A_PSK_LEN] = {
    0xd8, 0x53, 0xad, 0x19, 0x41, 0xb2, 0xdc, 0x53,
    0x50, 0xc7, 0x66, 0xcd, 0x72, 0x6e, 0xf7, 0xa5,
    0xdf, 0x7d, 0x5f, 0xa3, 0x90, 0x53, 0xbf, 0xac,
    0x26, 0x9c, 0xe7, 0x52, 0xd7, 0xa8, 0xb2, 0xab
  };
  static const guint8 expected_down[35] = {
    0x1c, 0x01, 0xb0, 0x00, 0xb2, 0x00, 0xb0, 0x00, 0xb1, 0x00,
    0x80, 0xb7, 0x80, 0xce, 0x80, 0xaa, 0x80, 0xbe, 0x80, 0xb1, 0x80, 0xc2,
    0x00, 0x00, 0x00, 0x00,
    0xb0, 0x00, 0xb2, 0x00, 0xb0, 0x00, 0xb1, 0x00, 0x00
  };
  static const guint8 expected_up[35] = {
    0x0e, 0x01, 0xb0, 0x00, 0xb2, 0x00, 0xb0, 0x00, 0xb1, 0x00,
    0x80, 0x94, 0x80, 0xc2, 0x80, 0x97, 0x80, 0xb1, 0x80, 0xa5, 0x80, 0x21,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
  };
  static const guint8 expected_img[10] = {
    0x05, 0x00, 0xb0, 0x00, 0xb2, 0x00, 0xb0, 0x00, 0xb1, 0x00
  };

  g_assert_cmpmem (goodix5e0a_psk, GOODIX5E0A_PSK_LEN,
                   expected_psk, GOODIX5E0A_PSK_LEN);
  g_assert_cmpmem (goodix5e0a_down_s12, sizeof (goodix5e0a_down_s12),
                   expected_down, sizeof (expected_down));
  g_assert_cmpmem (goodix5e0a_up_u01, sizeof (goodix5e0a_up_u01),
                   expected_up, sizeof (expected_up));
  g_assert_cmpmem (goodix5e0a_img_payload, sizeof (goodix5e0a_img_payload),
                   expected_img, sizeof (expected_img));
  g_assert_cmpmem (goodix5e0a_query_ae, sizeof (goodix5e0a_query_ae),
                   "\x00\x01\x00", 3);
  g_assert_cmpmem (goodix5e0a_session_d6, sizeof (goodix5e0a_session_d6),
                   "\x00\x00", 2);

  g_assert_cmpuint (GOODIX5E0A_PSK_FLAGS, ==, 0xbb020001u);
  g_assert_cmpuint (GOODIX5E0A_RESET_NUMBER, ==, 2048);
  g_assert_cmpstr (GOODIX5E0A_FIRMWARE_VERSION, ==,
                   "GFUSB_GM168SEC_APP_10036");
  g_assert_cmpuint (GOODIX5E0A_EP_IN, ==, 0x83);
  g_assert_cmpuint (GOODIX5E0A_EP_OUT, ==, 0x01);
  g_assert_cmpuint (GOODIX5E0A_INTERFACE, ==, 0);
}

static void
test_config_blob (void)
{
  /* 256 bytes, first byte 0xb0, trailing checksum byte 0x0e (PR #42). */
  g_assert_cmpuint (sizeof (goodix5e0a_config), ==, 256);
  g_assert_cmpuint (goodix5e0a_config[0], ==, 0xb0);
  g_assert_cmpuint (goodix5e0a_config[255], ==, 0x0e);
  g_assert_cmpuint (goodix5e0a_config[1], ==, 0x11);
}

static void
test_psk_read_request (void)
{
  /* 5e0a 0xe4 request: length + offset + flags + reserved, 4B LE each.
   * goodix_tls_build_command frames it as a 0xA0 command; the inner
   * payload follows the 4-byte outer header. */
  guint8 payload[16] = { 0 };
  g_autoptr(GByteArray) packet = NULL;

  FP_WRITE_UINT32_LE (payload, GOODIX5E0A_PSK_LEN);
  FP_WRITE_UINT32_LE (payload + 4, 0);
  FP_WRITE_UINT32_LE (payload + 8, GOODIX5E0A_PSK_FLAGS);

  packet = goodix_tls_build_command (0xe4, payload, sizeof (payload));
  g_assert_nonnull (packet);
  g_assert_cmpuint (packet->data[0], ==, 0xa0);
  g_assert_cmpuint (packet->data[4], ==, 0xe4);
  g_assert_cmpuint (FP_READ_UINT16_LE (packet->data + 5), ==, 17);
  g_assert_cmpmem (packet->data + 7, 16, payload, 16);
  g_assert_cmpuint (FP_READ_UINT32_LE (packet->data + 7 + 8),
                    ==, 0xbb020001u);
  g_assert_cmpuint (FP_READ_UINT32_LE (packet->data + 7), ==, 32);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/goodix5e0a/wire-unpack-roundtrip",
                   test_wire_unpack_roundtrip);
  g_test_add_func ("/goodix5e0a/geometry-descriptor",
                   test_geometry_descriptor);
  g_test_add_func ("/goodix5e0a/profile-constants",
                   test_profile_constants);
  g_test_add_func ("/goodix5e0a/config-blob", test_config_blob);
  g_test_add_func ("/goodix5e0a/psk-read-request", test_psk_read_request);
  return g_test_run ();
}
