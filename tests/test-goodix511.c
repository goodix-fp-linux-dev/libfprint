/*
 * Goodix 27c6:5110 / 27c6:5117 (511 family) golden tests.
 *
 * Profile data only (goodix511-profile.c + shared goodix-tls-* cores);
 * no hardware is involved. Pins the 88x80 wire geometry (8-byte header,
 * 22 groups/row, 5-byte trailer), the survey's crop mapping, config
 * checksum, PSK flags/hash and FDT payload bytes.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <glib.h>

#include "drivers/goodix511-profile.h"
#include "drivers/goodix-tls-config.h"
#include "drivers/goodix-tls-image.h"
#include "drivers/goodix-tls-psk.h"
#include "fpi-byte-utils.h"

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

/* Pack an 88x80 row-major frame after an 8-byte header, one group of
 * 4 pixels per 6 bytes, no tail. */
static void
pack_511_frame (const guint16 *pixels, guint8 *packed)
{
  memset (packed, 0, 8);
  for (guint y = 0; y < GOODIX511_SCAN_HEIGHT; y++)
    {
      guint8 *row = packed + 8 + y * (GOODIX511_SCAN_WIDTH / 4 * 6);
      for (guint x = 0; x < GOODIX511_SCAN_WIDTH; x += 4)
        pack_group (pixels + y * GOODIX511_SCAN_WIDTH + x, row + x / 4 * 6);
    }
}

static void
test_unpack_frame (void)
{
  g_autofree guint8 *packed = g_malloc (GOODIX511_PACKED_SIZE);
  g_autofree guint16 *expected = g_new (guint16, GOODIX511_FRAME_SIZE);
  g_autofree guint16 *actual = g_new0 (guint16, GOODIX511_FRAME_SIZE);
  g_autoptr(GError) error = NULL;

  for (guint i = 0; i < GOODIX511_FRAME_SIZE; i++)
    expected[i] = (guint16) ((i * 37 + 11) & 0xfff);

  pack_511_frame (expected, packed);
  /* Header bytes are skipped by the unpacker; sentinel them. */
  for (guint i = 0; i < 8; i++)
    packed[i] = 0xa5;
  g_assert_true (goodix_tls_image_unpack_frame (&GOODIX511_GEOMETRY,
                                                packed,
                                                GOODIX511_PACKED_SIZE,
                                                actual, &error));
  g_assert_cmpmem (actual, sizeof (guint16) * GOODIX511_FRAME_SIZE,
                   expected, sizeof (guint16) * GOODIX511_FRAME_SIZE);

  /* Wrong lengths rejected (header+rows only; the 5-byte trailer is
   * not part of the unpacked payload). */
  g_assert_false (goodix_tls_image_unpack_frame (&GOODIX511_GEOMETRY,
                                                 packed,
                                                 GOODIX511_PACKED_SIZE - 1,
                                                 actual, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_false (goodix_tls_image_unpack_frame (&GOODIX511_GEOMETRY,
                                                 packed,
                                                 GOODIX511_RAW_FRAME_SIZE,
                                                 actual, &error));
  g_assert_nonnull (error);
}

static void
test_crop_mapping (void)
{
  /* survey crop_frame: out[x + y*64] = full[x + y*88] (no squash
   * shift). The geometry descriptor mirrors this via
   * crop_stripe_8bit with crop_x=crop_y=0, stripe 64x80. */
  g_autofree guint8 *full = g_new (guint8, GOODIX511_FRAME_SIZE);
  g_autofree guint8 *stripe = g_new (guint8, GOODIX511_WIDTH *
                                           GOODIX511_HEIGHT);

  for (guint i = 0; i < GOODIX511_FRAME_SIZE; i++)
    full[i] = (guint8) ((i * 13 + 7) & 0xff);

  goodix_tls_image_crop_stripe_8bit (&GOODIX511_GEOMETRY, full, stripe);
  for (guint y = 0; y < GOODIX511_HEIGHT; y++)
    for (guint x = 0; x < GOODIX511_WIDTH; x++)
      g_assert_cmpuint (stripe[y * GOODIX511_WIDTH + x],
                        ==, full[y * GOODIX511_SCAN_WIDTH + x]);

  /* u16 crop: same mapping, >> squash_shift (0 here), clamped to 255. */
  {
    g_autofree guint16 *src = g_new (guint16, GOODIX511_FRAME_SIZE);
    g_autofree guint8 *stripe16 = g_new (guint8, GOODIX511_WIDTH *
                                                GOODIX511_HEIGHT);
    for (guint i = 0; i < GOODIX511_FRAME_SIZE; i++)
      src[i] = (guint16) ((i * 37 + 11) & 0xfff);
    goodix_tls_image_crop_stripe_u16 (&GOODIX511_GEOMETRY, src, stripe16);
    for (guint y = 0; y < GOODIX511_HEIGHT; y++)
      for (guint x = 0; x < GOODIX511_WIDTH; x++)
        {
          guint v = src[y * GOODIX511_SCAN_WIDTH + x];
          g_assert_cmpuint (stripe16[y * GOODIX511_WIDTH + x],
                            ==, (guint8) MIN (v, 255));
        }
  }
}

static void
test_config_and_constants (void)
{
  g_assert_cmpuint (GOODIX511_CONFIG_LEN, ==, 256);
  g_assert_cmpuint (GOODIX511_PACKED_SIZE, ==, 10568);
  g_assert_cmpuint (GOODIX511_RAW_FRAME_SIZE, ==, 10573);
  g_assert_cmpuint (goodix511_config[0], ==, 0x70);
  g_assert_cmpuint (goodix511_config[254], ==, 0x89);
  g_assert_cmpuint (goodix511_config[255], ==, 0x2e);

  /* 0xa5a5 checksum over the whole blob. */
  {
    g_autoptr(GByteArray) config = g_byte_array_new ();
    g_byte_array_append (config, goodix511_config,
                         sizeof (goodix511_config));
    goodix_tls_config_fix_checksum (config);
    g_assert_cmpmem (config->data, config->len,
                     goodix511_config, sizeof (goodix511_config));
  }

  g_assert_cmpuint (GOODIX511_GEOMETRY.width, ==, 88);
  g_assert_cmpuint (GOODIX511_GEOMETRY.height, ==, 80);
  g_assert_cmpuint (GOODIX511_GEOMETRY.groups_per_row, ==, 22);
  g_assert_cmpuint (GOODIX511_GEOMETRY.row_bytes, ==, 132);
  g_assert_cmpuint (GOODIX511_GEOMETRY.wire_rows, ==, 80);
  g_assert_cmpuint (GOODIX511_GEOMETRY.header_bytes, ==, 8);
  g_assert_cmpuint (GOODIX511_GEOMETRY.trailer_bytes, ==, 5);
  g_assert_cmpuint (GOODIX511_GEOMETRY.tail_pixel_count, ==, 0);
  g_assert_cmpuint (GOODIX511_GEOMETRY.crop_x, ==, 0);
  g_assert_cmpuint (GOODIX511_GEOMETRY.crop_y, ==, 0);
  g_assert_cmpuint (GOODIX511_GEOMETRY.stripe_width, ==, 64);
  g_assert_cmpuint (GOODIX511_GEOMETRY.stripe_height, ==, 80);
  g_assert_false (GOODIX511_GEOMETRY.stripe_transpose);
  g_assert_cmpuint (GOODIX511_GEOMETRY.squash_shift, ==, 0);

  /* Survey constants: PSK flags, reset number, firmware prefix. */
  g_assert_cmphex (GOODIX511_PSK_FLAGS, ==, 0xbb020003u);
  g_assert_cmpuint (GOODIX511_RESET_NUMBER, ==, 2048);
  g_assert_cmpstr (GOODIX511_FIRMWARE_VERSION, ==,
                   "GF_ST411SEC_APP_12117");

  /* Vendor-default preset PSK (survey goodix_511_psk_0). */
  g_assert_cmpuint (sizeof (goodix511_psk_0), ==, GOODIX511_PSK_LEN);
  g_assert_cmpuint (goodix511_psk_0[0], ==, 0xba);
  g_assert_cmpuint (goodix511_psk_0[31], ==, 0x43);

  /* FDT mode payload, verbatim (13 bytes, first byte 0x01). */
  static const guint8 expected_fdt[] = {
    0x01, 0x80, 0xaf, 0x80, 0xbf, 0x80, 0xa4, 0x80, 0xb8,
    0x80, 0xa8, 0x80, 0xb7
  };
  g_assert_cmpuint (sizeof (goodix511_fdt_mode), ==, sizeof (expected_fdt));
  g_assert_cmpmem (goodix511_fdt_mode, sizeof (expected_fdt),
                   expected_fdt, sizeof (expected_fdt));
}

static void
test_lsq_flat_field_default_off (void)
{
  /* Pin the opt-in default: process_frame keeps the survey
   * calibration-subtraction + squash_frame_linear path unless the
   * flag is flipped for a hardware trial. */
  g_assert_cmpuint (GOODIX511_LSQ_FLAT_FIELD, ==, 0);
}

static void
test_bestofn_default_off (void)
{
  /* Pin the opt-in default: the 511 driver keeps its single-frame
   * process+deliver path unless GOODIX511_BEST_OF_N is flipped for
   * a hardware trial. */
  g_assert_cmpuint (GOODIX511_BEST_OF_N, ==, 0);
  g_assert_cmpuint (GOODIX511_FRAMES_PER_TOUCH, ==, 3);
}

static void
test_psk_tlv_layout (void)
{
  /* 0xe4 reply payload layout (survey goodix_receive_preset_psk_read):
   * status byte, then TLV {flags LE, length LE}, then the PSK bytes.
   * goodix_tls_psk_check_pmk_hash() hardcodes the 55x4 TLV
   * (0xbb020007), so the 511 driver must not use it; this test pins
   * the 511 layout and the flag encoding instead. */
  guint8 payload[1 + 8 + 32];
  guint8 psk[32];

  payload[0] = 0x00;
  FP_WRITE_UINT32_LE (payload + 1, GOODIX511_PSK_FLAGS);
  FP_WRITE_UINT32_LE (payload + 5, 32);
  for (guint i = 0; i < 32; i++)
    psk[i] = goodix511_psk_0[i];
  memcpy (payload + 9, psk, 32);

  g_assert_cmphex (payload[1], ==, 0x03);
  g_assert_cmphex (payload[2], ==, 0x00);
  g_assert_cmphex (payload[3], ==, 0x02);
  g_assert_cmphex (payload[4], ==, 0xbb);
  g_assert_cmphex (payload[5], ==, 0x20);
  g_assert_cmpmem (payload + 9, 32, goodix511_psk_0, 32);

  /* A malformed reply (bad status) is rejected by the shared checker. */
  {
    g_autoptr(GError) error = NULL;
    payload[0] = 0x01;
    g_assert_false (goodix_tls_psk_check_pmk_hash (payload,
                                                   sizeof (payload),
                                                   goodix511_psk_0,
                                                   &error));
    g_assert_nonnull (error);
  }
}

int
main (int argc, char *argv[])
{
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/goodix511/geometry/unpack-frame",
                   test_unpack_frame);
  g_test_add_func ("/goodix511/geometry/crop-mapping",
                   test_crop_mapping);
  g_test_add_func ("/goodix511/config-and-constants",
                   test_config_and_constants);
  g_test_add_func ("/goodix511/psk-tlv-layout", test_psk_tlv_layout);
  g_test_add_func ("/goodix511/lsq-flat-field-default-off",
                  test_lsq_flat_field_default_off);
  g_test_add_func ("/goodix511/bestofn-default-off",
                  test_bestofn_default_off);

  return g_test_run ();
}
