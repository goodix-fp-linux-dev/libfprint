/*
 * Goodix 27c6:581a (Xiaomi GM168) profile tests.
 *
 * Pins the transposed 80x64 unpack round-trip, descriptor constants,
 * config/FDT bytes, PSK candidate digests and OTP decoding/patching
 * against the community goodixtls581a driver (PR #48). UNVALIDATED
 * ON HARDWARE.
 *
 * Copyright (C) 2026 Elvin Starry (port)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <glib.h>

#include "drivers/goodix581a.h"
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

/* The packed stream is sequential 6-byte groups of 4 samples; group
 * position s (0..1919) holds physical pixels (x = s / 64, y = s % 64).
 * Packing the physical frame in stream order reproduces the wire. */
static void
pack_581a_frame (const guint16 *expected, guint8 *packed)
{
  for (guint s = 0; s < GOODIX581A_FRAME_SIZE; s += 4)
    {
      guint16 group[4];
      for (guint i = 0; i < 4; i++)
        group[i] = expected[((s + i) % GOODIX581A_HEIGHT) * GOODIX581A_WIDTH +
                            (s + i) / GOODIX581A_HEIGHT];
      pack_group (group, packed + s / 4 * 6);
    }
}

static void
test_unpack_frame (void)
{
  g_autofree guint8 *packed = g_malloc (GOODIX581A_PACKED_FRAME_SIZE);
  g_autofree guint8 *packed_plus_footer =
    g_malloc (GOODIX581A_RAW_FRAME_SIZE);
  g_autofree guint16 *expected = g_new (guint16, GOODIX581A_FRAME_SIZE);
  g_autofree guint16 *actual = g_new0 (guint16, GOODIX581A_FRAME_SIZE);
  g_autoptr(GError) error = NULL;

  for (guint i = 0; i < GOODIX581A_FRAME_SIZE; i++)
    expected[i] = (guint16) ((i * 37 + 11) & 0xfff);

  pack_581a_frame (expected, packed);
  g_assert_true (goodix581a_unpack_frame (packed,
                                          GOODIX581A_PACKED_FRAME_SIZE,
                                          actual, &error));
  g_assert_cmpmem (actual, sizeof (guint16) * GOODIX581A_FRAME_SIZE,
                   expected, sizeof (guint16) * GOODIX581A_FRAME_SIZE);

  /* Footer bytes are not part of the packed frame. */
  memcpy (packed_plus_footer, packed, GOODIX581A_PACKED_FRAME_SIZE);
  packed_plus_footer[GOODIX581A_PACKED_FRAME_SIZE] = 0xa5;
  packed_plus_footer[GOODIX581A_PACKED_FRAME_SIZE + 1] = 0x5a;
  packed_plus_footer[GOODIX581A_PACKED_FRAME_SIZE + 2] = 0x00;
  packed_plus_footer[GOODIX581A_PACKED_FRAME_SIZE + 3] = 0xff;
  g_assert_false (goodix581a_unpack_frame (packed_plus_footer,
                                           GOODIX581A_RAW_FRAME_SIZE,
                                           actual, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  g_assert_false (goodix581a_unpack_frame (packed,
                                          GOODIX581A_PACKED_FRAME_SIZE - 1,
                                          actual, &error));
  g_assert_nonnull (error);
}

static void
test_stream_to_image_mapping (void)
{
  /* A single stream sample at stream index s must land at physical
   * (y = s % 64, x = s / 64). Build a frame with only pixel
   * (x=3, y=5) set and verify it survives the round trip. */
  g_autofree guint8 *packed = g_malloc (GOODIX581A_PACKED_FRAME_SIZE);
  g_autofree guint16 *expected = g_new0 (guint16, GOODIX581A_FRAME_SIZE);
  g_autofree guint16 *actual = g_new0 (guint16, GOODIX581A_FRAME_SIZE);
  g_autoptr(GError) error = NULL;

  expected[5 * GOODIX581A_WIDTH + 3] = 0xabc;
  pack_581a_frame (expected, packed);
  g_assert_true (goodix581a_unpack_frame (packed,
                                          GOODIX581A_PACKED_FRAME_SIZE,
                                          actual, &error));
  g_assert_cmpuint (actual[5 * GOODIX581A_WIDTH + 3], ==, 0xabc);
  for (guint i = 0; i < GOODIX581A_FRAME_SIZE; i++)
    if (i != 5 * GOODIX581A_WIDTH + 3)
      g_assert_cmpuint (actual[i], ==, 0);
}

static void
test_geometry_and_constants (void)
{
  /* Descriptor is framed as 80 transposed wire rows of 64 samples
   * (96 bytes); the core writes physical 80x64 row-major order. */
  g_assert_cmpuint (GOODIX581A_GEOMETRY.width, ==, 80);
  g_assert_cmpuint (GOODIX581A_GEOMETRY.height, ==, 64);
  g_assert_cmpuint (GOODIX581A_GEOMETRY.groups_per_row, ==, 16);
  g_assert_cmpuint (GOODIX581A_GEOMETRY.row_bytes, ==, 96);
  g_assert_cmpuint (GOODIX581A_GEOMETRY.wire_rows, ==, 80);
  g_assert_cmpuint (GOODIX581A_GEOMETRY.tail_pixel_count, ==, 0);
  g_assert_cmpuint (GOODIX581A_GEOMETRY.trailer_bytes, ==, 4);
  g_assert_true (GOODIX581A_GEOMETRY.wire_orientation ==
                 GOODIX_TLS_GEOM_WIRE_TRANSPOSED);
  g_assert_cmpuint (GOODIX581A_PACKED_FRAME_SIZE, ==, 7680);
  g_assert_cmpuint (GOODIX581A_RAW_FRAME_SIZE, ==, 7684);
  g_assert_cmpuint (GOODIX581A_PSK_TAG, ==, 0xbb020001u);
  g_assert_cmpuint (GOODIX581A_PSK_FLAGS, ==, 0xbb020001u);

  g_assert_cmpuint (sizeof (goodix581a_config), ==, 256);
  g_assert_cmpuint (goodix581a_config[0], ==, 0x58);
  g_assert_cmpuint (goodix581a_config[254], ==, 0xa1);
  g_assert_cmpuint (goodix581a_config[255], ==, 0x74);
  g_assert_cmpuint (sizeof (goodix581a_fdt_down), ==, 35);
  g_assert_cmpuint (sizeof (goodix581a_fdt_up), ==, 35);
  g_assert_cmpuint (sizeof (goodix581a_get_image_mode1), ==, 10);
  g_assert_cmpuint (sizeof (goodix581a_get_image_mode5), ==, 10);
  g_assert_cmpuint (sizeof (goodix581a_payload_36), ==, 35);
  g_assert_cmpuint (goodix581a_fdt_down[0], ==, 0x1c);
  g_assert_cmpuint (goodix581a_fdt_up[0], ==, 0x0e);
  g_assert_cmpuint (goodix581a_get_image_mode1[0], ==, 0x01);
  g_assert_cmpuint (goodix581a_get_image_mode5[0], ==, 0x05);
  g_assert_cmpuint (goodix581a_payload_36[0], ==, 0x0d);
}

static void
test_psk_candidates (void)
{
  /* SHA256 digests computed offline from the candidate keys. */
  static const struct { const char *name; const char *digest; } expected[] = {
    { "all-zero", "66687aadf862bd776c8fc18b8e9f8e20089714856ee233b3902a591d0d5f2925" },
    { "Goodix 5xx", "7c0df86d8f3ef0e45dcf63a2208c40cd9476a6247dbcef95afe485177c06f7f1" },
    { "erased-flash", "af9613760f72635fbdb44a5a0a63c39f12af30f950a6ee5c971be188e89c4051" },
  };

  g_assert_cmpuint (goodix581a_psk_candidate_count, ==, 3);
  for (guint i = 0; i < goodix581a_psk_candidate_count; i++)
    {
      g_autofree gchar *digest = g_compute_checksum_for_data (
        G_CHECKSUM_SHA256, goodix581a_psk_candidates[i].key,
        goodix581a_psk_candidates[i].length);
      g_assert_cmpstr (goodix581a_psk_candidates[i].name, ==,
                       expected[i].name);
      g_assert_cmpstr (digest, ==, expected[i].digest);
      g_assert_cmpuint (goodix581a_psk_candidates[i].length, ==, 32);
    }
}

static void
build_ft_otp (guint8 otp[64])
{
  guint8 ft_dac[4] = { 0x11, 0x22, 0x33, 0x44 };
  guint8 ft_info[23];
  gsize pos = 0;

  memset (otp, 0, 64);
  memcpy (otp + 0x0b, "FT-info-01234", 11); /* otp[0x0b..0x15] */
  otp[0x1c] = 0x55;
  memcpy (otp + 0x32, ft_dac, 4);
  /* FT_INFO tail: otp[0x32..0x3b] then otp[0x3e]. */
  otp[0x36] = 0x66;
  otp[0x3e] = 0x77;

  memcpy (ft_info + pos, otp + 0x0b, 11);
  pos += 11;
  ft_info[pos++] = otp[0x1c];
  memcpy (ft_info + pos, otp + 0x32, 10);
  pos += 10;
  ft_info[pos++] = otp[0x3e];
  otp[0x3d] = goodix581a_otp_crc8 (ft_info, pos);
}

static void
test_otp_crc8_and_decode (void)
{
  guint8 data[] = { 0x01, 0x02, 0x03 };
  /* CRC-8 poly 0x07 init 0, final ~crc: computed from the algorithm. */
  g_assert_cmpuint (goodix581a_otp_crc8 (data, sizeof (data)), ==, 0xb7);

  guint8 otp[64];
  Goodix581aOtpCalib calib;
  build_ft_otp (otp);
  /* FT DAC CRC: otp[0x32..0x35] -> otp[0x3e]. */
  otp[0x3e] = goodix581a_otp_crc8 (otp + 0x32, 4);
  /* Recompute FT_INFO CRC with final otp[0x3e]. */
  {
    guint8 ft_info[23];
    gsize pos = 0;
    memcpy (ft_info + pos, otp + 0x0b, 11);
    pos += 11;
    ft_info[pos++] = otp[0x1c];
    memcpy (ft_info + pos, otp + 0x32, 10);
    pos += 10;
    ft_info[pos++] = otp[0x3e];
    otp[0x3d] = goodix581a_otp_crc8 (ft_info, pos);
  }

  goodix581a_decode_otp (otp, &calib);
  g_assert_true (calib.ft_info_valid);
  g_assert_true (calib.ft_dac_valid);
  g_assert_cmpuint (calib.dac_source, ==, GOODIX581A_OTP_DAC_FT);
  g_assert_cmpuint (calib.dac[0], ==, 0x11);
  g_assert_cmpuint (calib.dac[3], ==, 0x44);
}

static void
test_otp_patch_payloads (void)
{
  guint8 otp[64];
  Goodix581aOtpCalib calib;
  guint8 cfg[256];
  guint8 fdt_down[35];
  guint8 fdt_up[35];
  guint8 mode1[10];
  guint8 mode5[10];
  guint8 payload_36[35];

  build_ft_otp (otp);
  otp[0x3e] = goodix581a_otp_crc8 (otp + 0x32, 4);
  {
    guint8 ft_info[23];
    gsize pos = 0;
    memcpy (ft_info + pos, otp + 0x0b, 11);
    pos += 11;
    ft_info[pos++] = otp[0x1c];
    memcpy (ft_info + pos, otp + 0x32, 10);
    pos += 10;
    ft_info[pos++] = otp[0x3e];
    otp[0x3d] = goodix581a_otp_crc8 (ft_info, pos);
  }
  /* Tcode/diff: raw 0x2a byte 0x12, complement 0xed at 0x2b. */
  otp[0x2a] = 0x12;
  otp[0x2b] = 0xed;
  /* FDT offset vote: a=1,b=1 -> 1. */
  otp[0x1b] = 0x11;

  goodix581a_decode_otp (otp, &calib);
  g_assert_true (calib.has_tcode_diff);
  /* raw 0x12: tcode = ((0x12 >> 4) + 1) << 4 = 0x20. */
  g_assert_cmpuint (calib.tcode, ==, 0x20);
  g_assert_true (calib.has_fdt_offset);
  g_assert_cmpuint (calib.fdt_offset, ==, 1);

  memcpy (cfg, goodix581a_config, sizeof (cfg));
  memcpy (fdt_down, goodix581a_fdt_down, sizeof (fdt_down));
  memcpy (fdt_up, goodix581a_fdt_up, sizeof (fdt_up));
  memcpy (mode1, goodix581a_get_image_mode1, sizeof (mode1));
  memcpy (mode5, goodix581a_get_image_mode5, sizeof (mode5));
  memcpy (payload_36, goodix581a_payload_36, sizeof (payload_36));

  goodix581a_apply_otp_to_payloads (&calib, cfg, sizeof (cfg),
                                    fdt_down, sizeof (fdt_down),
                                    fdt_up, sizeof (fdt_up),
                                    mode1, sizeof (mode1),
                                    mode5, sizeof (mode5),
                                    payload_36, sizeof (payload_36));

  /* DAC patched as LE16 pairs at offset 2 (and 26 for fdt_down). */
  g_assert_cmpuint (fdt_down[2], ==, 0x11);
  g_assert_cmpuint (fdt_down[3], ==, 0x00);
  g_assert_cmpuint (fdt_down[8], ==, 0x44);
  g_assert_cmpuint (fdt_down[26], ==, 0x11);
  g_assert_cmpuint (fdt_up[2], ==, 0x11);
  g_assert_cmpuint (mode1[2], ==, 0x11);
  g_assert_cmpuint (mode5[2], ==, 0x11);
  g_assert_cmpuint (payload_36[2], ==, 0x11);

  /* Config checksum must be a fixpoint: recomputing over the first 254
   * bytes with the 0xa5a5 seed yields the stored trailing word. */
  guint32 sum = 0xa5a5u;
  for (guint off = 0; off < 254; off += 2)
    sum += cfg[off] | ((guint32) cfg[off + 1] << 8);
  g_assert_cmpuint ((guint16) (0u - sum), ==,
                    cfg[254] | (cfg[255] << 8));
}

static void
test_otp_zero_no_patch (void)
{
  guint8 otp[64] = { 0 };
  Goodix581aOtpCalib calib;
  guint8 cfg[256];
  guint8 fdt_down[35];

  goodix581a_decode_otp (otp, &calib);
  g_assert_cmpuint (calib.dac_source, ==, GOODIX581A_OTP_DAC_NONE);
  g_assert_false (calib.has_tcode_diff);
  /* All-zero OTP: a=b=c=0, so the 2-of-3 vote trivially agrees on 0. */
  g_assert_true (calib.has_fdt_offset);
  g_assert_cmpuint (calib.fdt_offset, ==, 0);

  memcpy (cfg, goodix581a_config, sizeof (cfg));
  memcpy (fdt_down, goodix581a_fdt_down, sizeof (fdt_down));
  goodix581a_apply_otp_to_payloads (&calib, cfg, sizeof (cfg),
                                    fdt_down, sizeof (fdt_down),
                                    NULL, 0, NULL, 0, NULL, 0, NULL, 0);
  /* No DAC source: fdt_down untouched; checksum recomputed but the
   * original config is already a fixpoint. */
  g_assert_cmpmem (fdt_down, sizeof (fdt_down), goodix581a_fdt_down,
                   sizeof (goodix581a_fdt_down));
  g_assert_cmpmem (cfg, sizeof (cfg), goodix581a_config, sizeof (goodix581a_config));
}

static void
test_timeouts (void)
{
  /* Original PR #48: 32 KiB bulk-IN, 1500 ms twice for an image
   * (image_timeout = 5000). Image captures (start_capture, Mode 1 +
   * Mode 5) use the long timeout; command exchanges keep 3000 ms. */
  g_assert_cmpuint (GOODIX581A_MAX_TRANSFER, ==, 0x8000);
  g_assert_cmpuint (GOODIX581A_MAX_TRANSFER, ==, 32768);
  g_assert_cmpuint (GOODIX581A_USB_TIMEOUT, ==, 3000);
  g_assert_cmpuint (GOODIX581A_IMAGE_TIMEOUT, ==, 5000);
  g_assert_cmpuint (GOODIX581A_IMAGE_TIMEOUT, >, GOODIX581A_USB_TIMEOUT);
}

int
main (int argc, char *argv[])
{
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/goodix581a/image/unpack-frame", test_unpack_frame);
  g_test_add_func ("/goodix581a/image/stream-to-image-mapping",
                   test_stream_to_image_mapping);
  g_test_add_func ("/goodix581a/profile/geometry-and-constants",
                   test_geometry_and_constants);
  g_test_add_func ("/goodix581a/psk/candidates", test_psk_candidates);
  g_test_add_func ("/goodix581a/otp/crc8-and-decode",
                   test_otp_crc8_and_decode);
  g_test_add_func ("/goodix581a/otp/patch-payloads", test_otp_patch_payloads);
  g_test_add_func ("/goodix581a/otp/zero-no-patch", test_otp_zero_no_patch);
  g_test_add_func ("/goodix581a/timeouts", test_timeouts);

  return g_test_run ();
}
