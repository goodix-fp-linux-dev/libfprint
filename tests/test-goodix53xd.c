/*
 * Goodix 27c6:538d / 27c6:521d golden tests.
 *
 * Profile data only (goodix53xd-profile.c + shared goodix-tls-* cores);
 * no hardware is involved. Pins the 64x80 wire geometry (6 bytes per 4
 * pixels, no header/trailer), the unpack round-trip, crop/stretch,
 * config checksums, PSK flags/hash and FDT payload bytes.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <glib.h>
#include <unistd.h>

#include "drivers/goodix53xd-profile.h"
#include "drivers/goodix53xd_match.h"
#include "drivers/goodix-tls-config.h"
#include "drivers/goodix-tls-image.h"
#include "drivers/goodix-tls-psk.h"
#include "fpi-byte-utils.h"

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
pack_frame (const guint16 *pixels, guint8 *packed)
{
  for (guint y = 0; y < GOODIX53XD_SCAN_HEIGHT; y++)
    {
      guint8 *row = packed + y * (GOODIX53XD_SCAN_WIDTH / 4 * 6);
      for (guint x = 0; x < GOODIX53XD_SCAN_WIDTH; x += 4)
        pack_group (pixels + y * GOODIX53XD_SCAN_WIDTH + x, row + x / 4 * 6);
    }
}

static void
test_unpack_frame (void)
{
  g_autofree guint8 *packed = g_malloc (GOODIX53XD_PACKED_SIZE);
  g_autofree guint16 *expected = g_new (guint16, GOODIX53XD_FRAME_SIZE);
  g_autofree guint16 *actual = g_new0 (guint16, GOODIX53XD_FRAME_SIZE);
  g_autoptr(GError) error = NULL;

  for (guint i = 0; i < GOODIX53XD_FRAME_SIZE; i++)
    expected[i] = (guint16) ((i * 7919 + 13) & 0xfff);
  pack_frame (expected, packed);

  g_assert_true (goodix_tls_image_unpack_frame (&GOODIX53XD_GEOMETRY,
                                                packed,
                                                GOODIX53XD_PACKED_SIZE,
                                                actual, &error));
  g_assert_cmpmem (actual, sizeof (guint16) * GOODIX53XD_FRAME_SIZE,
                   expected, sizeof (guint16) * GOODIX53XD_FRAME_SIZE);

  /* Wrong lengths rejected. */
  g_assert_false (goodix_tls_image_unpack_frame (&GOODIX53XD_GEOMETRY,
                                                 packed,
                                                 GOODIX53XD_PACKED_SIZE - 1,
                                                 actual, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_false (goodix_tls_image_unpack_frame (&GOODIX53XD_GEOMETRY,
                                                 packed,
                                                 GOODIX53XD_PACKED_SIZE + 1,
                                                 actual, &error));
  g_assert_nonnull (error);

  /* 521d geometry is identical. */
  g_assert_true (goodix_tls_image_unpack_frame (&GOODIX52XD_GEOMETRY,
                                                packed,
                                                GOODIX52XD_PACKED_SIZE,
                                                actual, &error));
  g_assert_cmpmem (actual, sizeof (guint16) * GOODIX53XD_FRAME_SIZE,
                   expected, sizeof (guint16) * GOODIX53XD_FRAME_SIZE);
}

static void
test_crop_identity (void)
{
  g_autofree guint8 *full = g_new (guint8, GOODIX53XD_FRAME_SIZE);
  g_autofree guint8 *stripe = g_new (guint8, GOODIX53XD_FRAME_SIZE);

  for (guint i = 0; i < GOODIX53XD_FRAME_SIZE; i++)
    full[i] = (guint8) ((i * 13 + 7) & 0xff);
  goodix_tls_image_crop_stripe_8bit (&GOODIX53XD_GEOMETRY, full, stripe);
  g_assert_cmpmem (stripe, GOODIX53XD_FRAME_SIZE, full,
                   GOODIX53XD_FRAME_SIZE);
}

static void
test_config_and_constants (void)
{
  GByteArray *cfg;
  guint32 sum;

  /* Geometry / identity. */
  g_assert_cmpuint (GOODIX53XD_WIDTH, ==, 64);
  g_assert_cmpuint (GOODIX53XD_HEIGHT, ==, 80);
  g_assert_cmpuint (GOODIX53XD_FRAME_SIZE, ==, 5120);
  g_assert_cmpuint (GOODIX53XD_PACKED_SIZE, ==, 7680);
  g_assert_cmpuint (GOODIX53XD_PSK_FLAGS, ==, 0xbb020001u);
  g_assert_cmpuint (GOODIX53XD_RESET_NUMBER, ==, 2048);
  g_assert_cmpstr (GOODIX53XD_FIRMWARE_VERSION, ==,
                   "GF5298_GM168SEC_APP_13016");
  g_assert_cmpstr (GOODIX52XD_FIRMWARE_VERSION, ==,
                   "GFUSB_GM168SEC_APP_10019");
  g_assert_cmpuint (GOODIX52XD_CAP_FRAMES, ==, 10);
  g_assert_cmpuint (GOODIX53XD_ENROLL_SAMPLES, ==, 16);
  g_assert_cmpuint (GOODIX53XD_MIN_CAPTURE_KEYPOINTS, ==, 8);

  /* Config checksums (0xa5a5-complement scheme). */
  cfg = g_byte_array_new ();
  g_byte_array_append (cfg, goodix53xd_config, sizeof (goodix53xd_config));
  sum = 0xa5a5;
  for (gsize i = 0; i + 2 < cfg->len; i += 2)
    sum = (sum + FP_READ_UINT16_LE (cfg->data + i)) & 0xffff;
  g_assert_cmphex ((0x10000 - sum) & 0xffff,
                   ==, FP_READ_UINT16_LE (cfg->data + cfg->len - 2));
  g_byte_array_unref (cfg);

  cfg = g_byte_array_new ();
  g_byte_array_append (cfg, goodix52xd_config, sizeof (goodix52xd_config));
  sum = 0xa5a5;
  for (gsize i = 0; i + 2 < cfg->len; i += 2)
    sum = (sum + FP_READ_UINT16_LE (cfg->data + i)) & 0xffff;
  g_assert_cmphex ((0x10000 - sum) & 0xffff,
                   ==, FP_READ_UINT16_LE (cfg->data + cfg->len - 2));
  g_byte_array_unref (cfg);

  /* The two configs differ only at bytes 175 and 235 (plus checksum). */
  g_assert_cmpmem (goodix53xd_config, 175, goodix52xd_config, 175);
  g_assert_cmphex (goodix53xd_config[175], ==, 0xe7);
  g_assert_cmphex (goodix52xd_config[175], ==, 0xea);
  g_assert_cmphex (goodix53xd_config[235], ==, 0xdc);
  g_assert_cmphex (goodix52xd_config[235], ==, 0xe8);

  /* FDT payloads. */
  g_assert_cmpuint (goodix53xd_fdt_mode[0], ==, 0x0d);
  g_assert_cmpuint (goodix53xd_fdt_mode[2], ==, 0x28);
  g_assert_cmpuint (goodix52xd_fdt_mode[2], ==, 0x27);
  g_assert_cmpuint (goodix52xd_fdt_down[0], ==, 0x9c);
  g_assert_cmpuint (goodix52xd_fdt_down[39 - 1], ==, 0x00);
}

static void
test_psk_hash (void)
{
  /* goodix53xd_psk_0 is the SHA-256 of the all-zero 32-byte PSK. */
  static const guint8 zero_hash[32] = {
    0x66, 0x68, 0x7a, 0xad, 0xf8, 0x62, 0xbd, 0x77, 0x6c, 0x8f, 0xc1, 0x8b,
    0x8e, 0x9f, 0x8e, 0x20, 0x08, 0x97, 0x14, 0x85, 0x6e, 0xe2, 0x33, 0xb3,
    0x90, 0x2a, 0x59, 0x1d, 0x0d, 0x5f, 0x29, 0x25
  };
  g_assert_cmpmem (goodix53xd_psk_0, 32, zero_hash, 32);

  /* A well-formed 0xe4 reply validates via the shared helper. */
  guint8 payload[9 + 32];
  static const guint8 prefix[] = {
    0x00, 0x07, 0x00, 0x02, 0xbb, 0x20, 0x00, 0x00, 0x00,
  };
  g_autoptr(GError) error = NULL;

  memcpy (payload, prefix, sizeof (prefix));
  memcpy (payload + sizeof (prefix), goodix53xd_psk_0, 32);
  g_assert_true (goodix_tls_psk_check_pmk_hash (payload, sizeof (payload),
                                                goodix53xd_psk_0, &error));
  payload[10] ^= 0xff;
  g_assert_false (goodix_tls_psk_check_pmk_hash (payload, sizeof (payload),
                                                 goodix53xd_psk_0, &error));
  g_assert_no_error (error);
}

static void
test_squash_frame_linear (void)
{
  guint16 frame[GOODIX53XD_FRAME_SIZE];
  guint8 out[GOODIX53XD_FRAME_SIZE];

  for (guint i = 0; i < GOODIX53XD_FRAME_SIZE; i++)
    frame[i] = (guint16) (i % 4096);
  goodix53xd_squash_frame_linear (frame, out);
  g_assert_cmpuint (out[0], ==, 0);
  g_assert_cmpuint (out[4095], ==, 255);
  g_assert_cmpuint (out[2048], ==, 127);

  /* Constant frame -> all zero (no divide by zero). */
  for (guint i = 0; i < GOODIX53XD_FRAME_SIZE; i++)
    frame[i] = 1000;
  goodix53xd_squash_frame_linear (frame, out);
  g_assert_cmpuint (out[0], ==, 0);
  g_assert_cmpuint (out[GOODIX53XD_FRAME_SIZE - 1], ==, 0);
}

static void
test_mean_frame (void)
{
  guint16 f0[GOODIX53XD_FRAME_SIZE];
  guint16 f1[GOODIX53XD_FRAME_SIZE];
  const guint16 *frames[2] = { f0, f1 };
  float mean[GOODIX53XD_FRAME_SIZE];

  for (guint i = 0; i < GOODIX53XD_FRAME_SIZE; i++)
    {
      f0[i] = 100;
      f1[i] = 200;
    }
  goodix53xd_mean_frame (frames, 2, mean);
  g_assert_cmpfloat (mean[0], ==, 150.0f);
  g_assert_cmpfloat (mean[GOODIX53XD_FRAME_SIZE - 1], ==, 150.0f);
}

static void
test_calib_roundtrip (void)
{
  g_autofree char *path =
    g_build_filename (g_get_tmp_dir (), "goodix53xd-calib-test.bin", NULL);
  GArray *calib;
  g_autoptr(GError) error = NULL;
  float mean[GOODIX53XD_FRAME_SIZE];

  for (guint i = 0; i < GOODIX53XD_FRAME_SIZE; i++)
    mean[i] = 100.0f + (float) (i % 100) * 2.0f;

  calib = g_array_new (FALSE, FALSE, sizeof (Goodix53xdCalibSession));
  goodix53xd_calib_add (calib, 42, mean);
  g_assert_true (goodix53xd_calib_save (calib, path, &error));
  g_array_unref (calib);

  calib = goodix53xd_calib_load (path, &error);
  g_assert_nonnull (calib);
  g_assert_cmpuint (calib->len, ==, 1);
  g_assert_cmpuint (g_array_index (calib, Goodix53xdCalibSession, 0).session,
                    ==, 42);
  g_assert_cmpfloat (g_array_index (calib, Goodix53xdCalibSession, 0).mean[0],
                     ==, 100.0f);
  g_assert_cmpfloat (g_array_index (calib, Goodix53xdCalibSession, 0).mean[1],
                     ==, 102.0f);

  /* FPN excluding the only session is FALSE; a second session works. */
  float fpn[GOODIX53XD_FRAME_SIZE];
  g_assert_false (goodix53xd_calib_fpn_excluding (calib, 42, fpn));
  goodix53xd_calib_add (calib, 43, mean);
  g_assert_true (goodix53xd_calib_fpn_excluding (calib, 42, fpn));
  g_assert_cmpfloat (fpn[0], ==, 100.0f);

  g_array_unref (calib);
  unlink (path);
}

int
main (int argc, char *argv[])
{
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/goodix53xd/geometry/unpack-frame", test_unpack_frame);
  g_test_add_func ("/goodix53xd/geometry/crop-identity", test_crop_identity);
  g_test_add_func ("/goodix53xd/config-and-constants",
                   test_config_and_constants);
  g_test_add_func ("/goodix53xd/psk-hash", test_psk_hash);
  g_test_add_func ("/goodix53xd/match/squash-frame-linear",
                   test_squash_frame_linear);
  g_test_add_func ("/goodix53xd/match/mean-frame", test_mean_frame);
  g_test_add_func ("/goodix53xd/match/calib-roundtrip",
                   test_calib_roundtrip);

  return g_test_run ();
}
