/*
 * Goodix 27c6:5503 golden tests for the shared-core port.
 *
 * Covers the profile geometry (64x80, 16 groups/row, header 0,
 * trailer 4), the calibration-subtract + min-max squash pipeline
 * (ported from goodix5xx.c), the 256-byte config (trailing 0xa5a5
 * checksum fixpoint), the PSK flags/hash and FDT payloads, and the
 * 0x0c/0x0e FDT prefixing.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <glib.h>

#include "drivers/goodix5503.h"
#include "fpi-byte-utils.h"
#include "drivers/goodix5503-profile.h"
#include "drivers/goodix-tls-image.h"
#include "drivers/goodix-tls-config.h"
#include "drivers/goodix-tls-psk.h"
#include "drivers/goodix-tls-proto.h"

static void
pack_group (const guint16 *pixels,
            guint8        *packed)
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

/* Pack a 64x80 row-major frame: 16 groups of 6 bytes per row. */
static void
pack_5503_frame (const guint16 *pixels, guint8 *packed)
{
  for (gsize i = 0; i < GOODIX5503_FRAME_SIZE; i += 4)
    pack_group (pixels + i, packed + i / 4 * 6);
}

/* Original goodix5xx.c linear_subtract_inplace (saturating) and
 * squash_frame_linear (min-max), pinned as reference helpers. */
static void
ref_linear_subtract_inplace (guint16 *src, const guint16 *by, guint16 len)
{
  for (guint16 n = 0; n != len; ++n)
    src[n] = src[n] > by[n] ? src[n] - by[n] : 0;
}

static void
ref_squash_frame_linear (const guint16 *frame, guint8 *squashed,
                         guint16 frame_size)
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

static void
test_unpack_frame (void)
{
  g_autofree guint8 *packed = g_malloc (GOODIX5503_PACKED_FRAME_SIZE);
  g_autofree guint16 *expected = g_new (guint16, GOODIX5503_FRAME_SIZE);
  g_autofree guint16 *actual = g_new0 (guint16, GOODIX5503_FRAME_SIZE);
  g_autoptr(GError) error = NULL;

  for (guint i = 0; i < GOODIX5503_FRAME_SIZE; i++)
    expected[i] = (guint16) ((i * 37 + 11) & 0xfff);

  pack_5503_frame (expected, packed);
  g_assert_true (goodix_tls_image_unpack_frame (&GOODIX5503_GEOMETRY,
                                                packed,
                                                GOODIX5503_PACKED_FRAME_SIZE,
                                                actual, &error));
  g_assert_cmpmem (actual, sizeof (guint16) * GOODIX5503_FRAME_SIZE,
                   expected, sizeof (guint16) * GOODIX5503_FRAME_SIZE);

  /* Trailer is not part of the packed payload: reject off-by-one
   * lengths in either direction. */
  g_assert_false (goodix_tls_image_unpack_frame (&GOODIX5503_GEOMETRY,
                                                 packed,
                                                 GOODIX5503_PACKED_FRAME_SIZE - 1,
                                                 actual, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_false (goodix_tls_image_unpack_frame (&GOODIX5503_GEOMETRY,
                                                 packed,
                                                 GOODIX5503_PACKED_FRAME_SIZE + 1,
                                                 actual, &error));
  g_assert_nonnull (error);
}

static void
test_geometry_and_constants (void)
{
  g_assert_cmpuint (GOODIX5503_GEOMETRY.width, ==, 64);
  g_assert_cmpuint (GOODIX5503_GEOMETRY.height, ==, 80);
  g_assert_cmpuint (GOODIX5503_GEOMETRY.groups_per_row, ==, 16);
  g_assert_cmpuint (GOODIX5503_GEOMETRY.row_bytes, ==, 96);
  g_assert_cmpuint (GOODIX5503_GEOMETRY.wire_rows, ==, 80);
  g_assert_cmpuint (GOODIX5503_GEOMETRY.header_bytes, ==, 0);
  g_assert_cmpuint (GOODIX5503_GEOMETRY.trailer_bytes, ==, 4);
  g_assert_cmpuint (GOODIX5503_GEOMETRY.tail_pixel_count, ==, 0);
  g_assert_true (GOODIX5503_GEOMETRY.wire_orientation ==
                 GOODIX_TLS_GEOM_WIRE_ROW_MAJOR);
  g_assert_cmpuint (GOODIX5503_GEOMETRY.stripe_width, ==, 64);
  g_assert_cmpuint (GOODIX5503_GEOMETRY.stripe_height, ==, 80);
  g_assert_false (GOODIX5503_GEOMETRY.stripe_transpose);
  g_assert_cmpuint (GOODIX5503_PACKED_FRAME_SIZE,
                    ==, GOODIX5503_HEIGHT * 96);
  g_assert_cmpuint (GOODIX5503_PLAINTEXT_SIZE,
                    ==, GOODIX5503_PACKED_FRAME_SIZE + 4);

  g_assert_cmpuint (GOODIX5503_CONFIG_LEN, ==, 256);
  g_assert_cmpuint (goodix5503_config[0], ==, 0x58);
  g_assert_cmpuint (goodix5503_config[1], ==, 0x11);
  g_assert_cmpuint (goodix5503_config[254], ==, 0xa4);
  g_assert_cmpuint (goodix5503_config[255], ==, 0x74);

  /* PSK flags and reference hash (zero PSK, from goodix5503.h). */
  g_assert_cmphex (GOODIX5503_PSK_FLAGS, ==, 0xbb020007u);
  g_assert_cmpuint (goodix5503_pmk_hash[0], ==, 0x81);
  g_assert_cmpuint (goodix5503_pmk_hash[31], ==, 0x61);
  g_assert_cmpuint (sizeof (goodix5503_pmk_hash), ==, 32);
}

static void
test_config_checksum_fixpoint (void)
{
  GByteArray *config = g_byte_array_new ();

  g_byte_array_append (config, goodix5503_config,
                       sizeof (goodix5503_config));
  /* The shipped blob already satisfies the 0xa5a5 checksum scheme. */
  goodix_tls_config_fix_checksum (config);
  g_assert_cmpmem (config->data, config->len,
                   goodix5503_config, sizeof (goodix5503_config));
  g_byte_array_free (config, TRUE);
}

static void
test_pmk_hash_check (void)
{
  /* Well-formed 0xe4 reply: status 0x00 + TLV 0xbb020007 + len 0x20
   * + the 32-byte reference hash. */
  guint8 good[41];
  guint8 bad[41];
  g_autoptr(GError) error = NULL;

  good[0] = 0x00;
  good[1] = 0x07; good[2] = 0x00; good[3] = 0x02; good[4] = 0xbb;
  good[5] = 0x20; good[6] = 0x00; good[7] = 0x00; good[8] = 0x00;
  memcpy (good + 9, goodix5503_pmk_hash, 32);

  g_assert_true (goodix_tls_psk_check_pmk_hash (good, sizeof (good),
                                                goodix5503_pmk_hash, &error));
  g_assert_no_error (error);

  memcpy (bad, good, sizeof (bad));
  bad[9] ^= 0x01; /* valid shape, wrong hash: FALSE with no error */
  g_assert_false (goodix_tls_psk_check_pmk_hash (bad, sizeof (bad),
                                                 goodix5503_pmk_hash, &error));
  g_assert_no_error (error);

  memcpy (bad, good, sizeof (bad));
  bad[4] = 0xbc; /* wrong TLV: malformed */
  g_assert_false (goodix_tls_psk_check_pmk_hash (bad, sizeof (bad),
                                                 goodix5503_pmk_hash, &error));
  g_assert_nonnull (error);
}

static void
test_fdt_payloads (void)
{
  /* fdt_mode is sent as-is (22 bytes, 0x0d prefix included). */
  g_assert_cmpuint (sizeof (goodix5503_fdt_mode), ==, 22);
  g_assert_cmpuint (goodix5503_fdt_mode[0], ==, 0x0d);
  g_assert_cmpuint (goodix5503_fdt_mode[1], ==, 0x01);

  /* down/up exclude the 0x0c/0x0e prefix the driver prepends. */
  g_assert_cmpuint (sizeof (goodix5503_fdt_down), ==, 21);
  g_assert_cmpuint (goodix5503_fdt_down[0], ==, 0x01);
  g_assert_cmpuint (sizeof (goodix5503_fdt_up), ==, 21);
  g_assert_cmpuint (goodix5503_fdt_up[0], ==, 0x01);

  g_assert_cmpuint (sizeof (goodix5503_get_image), ==, 10);
  g_assert_cmpuint (goodix5503_get_image[0], ==, 0x01);
  g_assert_cmpuint (goodix5503_get_image[1], ==, 0x00);
}

static void
test_pipeline_synthetic (void)
{
  /* Calibration = constant 1000; finger frame = 1000 + ridge signal
   * in [200, 3000]. After subtraction the min/max squash must map the
   * extremes to 0/255 and preserve the gradient. */
  g_autofree guint16 *frame = g_new (guint16, GOODIX5503_FRAME_SIZE);
  g_autofree guint16 *calibration = g_new (guint16, GOODIX5503_FRAME_SIZE);
  g_autofree guint8 *squashed = g_new (guint8, GOODIX5503_FRAME_SIZE);

  for (gsize i = 0; i < GOODIX5503_FRAME_SIZE; i++)
    calibration[i] = 1000;
  for (guint y = 0; y < GOODIX5503_HEIGHT; y++)
    for (guint x = 0; x < GOODIX5503_WIDTH; x++)
      frame[y * GOODIX5503_WIDTH + x] = 1200 + ((x % 4) * 900);

  ref_linear_subtract_inplace (frame, calibration, GOODIX5503_FRAME_SIZE);
  ref_squash_frame_linear (frame, squashed, GOODIX5503_FRAME_SIZE);

  g_assert_cmpuint (squashed[0], ==, 0);          /* min (x % 4 == 0) */
  g_assert_cmpuint (squashed[3], ==, 255);        /* max (x % 4 == 3) */
  g_assert_cmpuint (squashed[1], ==, (900 * 0xff / 2700));
  g_assert_cmpuint (squashed[2], ==, (1800 * 0xff / 2700));
  g_assert_cmpuint (squashed[GOODIX5503_WIDTH], ==, 0);
  g_assert_cmpuint (squashed[GOODIX5503_WIDTH + 3], ==, 255);

  /* Constant frame: max == min, everything squashes to 0 (no div by 0). */
  for (gsize i = 0; i < GOODIX5503_FRAME_SIZE; i++)
    frame[i] = 500;
  ref_squash_frame_linear (frame, squashed, GOODIX5503_FRAME_SIZE);
  for (gsize i = 0; i < GOODIX5503_FRAME_SIZE; i++)
    g_assert_cmpuint (squashed[i], ==, 0);
}

static void
test_get_image_command_framing (void)
{
  /* The 0x20 get-image command must frame exactly like the proto core
   * does for every other command: inner cmd/len/payload/checksum in an
   * outer 0xa0 container, padded to 64 bytes. */
  g_autoptr(GByteArray) packet = goodix_tls_build_command (
    0x20, goodix5503_get_image, sizeof (goodix5503_get_image));
  g_autoptr(GError) error = NULL;

  g_assert_cmpuint (packet->len, ==, 64);
  g_assert_cmpuint (packet->data[0], ==, 0xa0);
  g_assert_cmpuint (packet->data[4], ==, 0x20);
  g_assert_cmpuint (FP_READ_UINT16_LE (packet->data + 5),
                    ==, GOODIX5503_GET_IMAGE_LEN + 1);
  g_assert_cmpmem (packet->data + 7, GOODIX5503_GET_IMAGE_LEN,
                   goodix5503_get_image, GOODIX5503_GET_IMAGE_LEN);
  /* The builder pads to a 64-byte boundary; validate the unpadded
   * container (declared length + 4) instead. */
  {
    gsize declared = FP_READ_UINT16_LE (packet->data + 1) + 4;
    g_assert_cmpuint (declared, ==, 4 + 4 + GOODIX5503_GET_IMAGE_LEN);
    g_assert_true (goodix_tls_validate_container (packet->data, declared,
                                                  0xa0, &error));
    g_assert_no_error (error);
  }
}

int
main (int argc, char *argv[])
{
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/goodix5503/image/unpack-frame", test_unpack_frame);
  g_test_add_func ("/goodix5503/profile/geometry-and-constants",
                   test_geometry_and_constants);
  g_test_add_func ("/goodix5503/profile/config-checksum-fixpoint",
                   test_config_checksum_fixpoint);
  g_test_add_func ("/goodix5503/psk/pmk-hash-check", test_pmk_hash_check);
  g_test_add_func ("/goodix5503/profile/fdt-payloads", test_fdt_payloads);
  g_test_add_func ("/goodix5503/image/pipeline-synthetic",
                   test_pipeline_synthetic);
  g_test_add_func ("/goodix5503/protocol/get-image-framing",
                   test_get_image_command_framing);

  return g_test_run ();
}
