/*
 * Goodix 53x5 pure helper tests
 *
 * Copyright (C) 2026 Elvin Starry (port)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <glib.h>

#include "drivers/goodix53x5-profile.h"
#include "drivers/goodix53x5_proto.h"
#include "drivers/goodix-tls-image.h"
#include "drivers/goodix-tls-config.h"
#include <openssl/sha.h>

static void
pack_group (const guint16 *pixels, guint8 *packed)
{
  packed[0] = ((pixels[1] & 0x0f) << 4) | (pixels[0] >> 8);
  packed[1] = pixels[0] & 0xff;
  packed[2] = pixels[2] & 0xff;
  packed[3] = pixels[1] >> 4;
  packed[4] = pixels[3] >> 4;
  packed[5] = ((pixels[2] >> 8) & 0x0f) | ((pixels[3] & 0x0f) << 4);
}

static void
test_geometry_constants (void)
{
  g_assert_cmpuint (GOODIX53X5_GEOMETRY.width, ==, 108);
  g_assert_cmpuint (GOODIX53X5_GEOMETRY.height, ==, 88);
  g_assert_cmpuint (GOODIX53X5_GEOMETRY.groups_per_row, ==, 27);
  g_assert_cmpuint (GOODIX53X5_GEOMETRY.row_bytes, ==, 162);
  g_assert_cmpuint (GOODIX53X5_GEOMETRY.wire_rows, ==, 88);
  g_assert_cmpuint (GOODIX53X5_GEOMETRY.packed_group_bytes, ==, 6);
  g_assert_cmpuint (GOODIX53X5_GEOMETRY.pixels_per_group, ==, 4);
  g_assert_true (GOODIX53X5_GEOMETRY.wire_orientation ==
                 GOODIX_TLS_GEOM_WIRE_ROW_MAJOR);
  g_assert_cmpuint (GOODIX53X5_GEOMETRY.squash_shift, ==, 4);
  g_assert_cmpuint (GOODIX53X5_SENSOR_PIXELS, ==, 108 * 88);
  g_assert_cmpuint (GOODIX53X5_SENSOR_WIDTH, ==, 108);
  g_assert_cmpuint (GOODIX53X5_SENSOR_HEIGHT, ==, 88);
  g_assert_cmpuint (GOODIX53X5_ENLARGE_FACTOR, ==, 2);
  g_assert_cmpuint (GOODIX53X5_USB_CHUNK_SIZE, ==, 64);
  g_assert_cmpuint (sizeof (goodix53x5_default_config), ==, 256);
  g_assert_cmpuint (sizeof (goodix53x5_otp_hash_table), ==, 256);
  g_assert_cmpuint (goodix53x5_default_config[0], ==, 0x40);
  g_assert_cmpuint (goodix53x5_otp_hash_table[0], ==, 0x00);
  g_assert_cmpuint (goodix53x5_otp_hash_table[1], ==, 0x07);
  g_assert_cmpuint (goodix53x5_otp_hash_table[255], ==, 0xf3);
  /* PSK hash constant is SHA-256 of the all-zero 32-byte PSK. */
  {
    guint8 zero[32] = { 0 };
    guint8 digest[SHA256_DIGEST_LENGTH];
    SHA256 (zero, sizeof (zero), digest);
    static const guint8 expected[32] = GOODIX53X5_PSK_HASH;
    g_assert_cmpmem (digest, 32, expected, 32);
  }
  {
    static const guint8 wb[GOODIX53X5_PSK_WHITE_BOX_LEN] = GOODIX53X5_PSK_WHITE_BOX;
    g_assert_cmpuint (sizeof (wb), ==, 96);
    g_assert_cmpuint (wb[0], ==, 0xec);
    g_assert_cmpuint (wb[95], ==, 0xc5);
  }
}

static void
test_unpack_group_matches_shared (void)
{
  guint16 pixels[4] = { 0xabc, 0x123, 0xfff, 0x001 };
  guint8 packed[6];
  guint16 out[4];

  pack_group (pixels, packed);
  goodix_tls_image_unpack_group (packed, out);
  for (guint i = 0; i < 4; i++)
    g_assert_cmphex (out[i], ==, pixels[i]);
}

static void
test_decode_image_roundtrip (void)
{
  guint16 *pixels;
  guint8 *packed = g_malloc (GOODIX53X5_SENSOR_PIXELS / 4 * 6);
  guint16 expected[GOODIX53X5_SENSOR_PIXELS];

  for (guint i = 0; i < GOODIX53X5_SENSOR_PIXELS; i++)
    expected[i] = (guint16) ((i * 7 + 3) & 0xfff);
  for (guint g = 0; g < GOODIX53X5_SENSOR_PIXELS / 4; g++)
    pack_group (expected + g * 4, packed + g * 6);

  g_assert_true (goodix53x5_decode_image (packed, GOODIX53X5_SENSOR_PIXELS / 4 * 6,
                                          &pixels));
  g_assert_cmpmem (pixels, GOODIX53X5_SENSOR_PIXELS * 2,
                   expected, GOODIX53X5_SENSOR_PIXELS * 2);
  g_free (pixels);
  g_free (packed);
}

static void
test_encode_decode_message (void)
{
  guint8 payload[3] = { 0x11, 0x22, 0x33 };
  gsize len = 0;
  guint8 *wire = goodix53x5_encode_message (GOODIX53X5_CAT_FDT,
                                            GOODIX53X5_CMD_FDT_DOWN,
                                            payload, sizeof (payload), &len);
  guint8 cat, cmd;
  guint8 *out_payload;
  gsize out_len;

  /* Frame: cmd|(0x3<<4)|(0x1<<1)=0x32, size=payload+1=4 LE, payload, 0xAA-sum checksum. */
  g_assert_cmpuint (len, ==, 64);
  g_assert_cmpuint (wire[0], ==, 0x32);
  g_assert_cmpuint (wire[1], ==, 4);
  g_assert_cmpuint (wire[2], ==, 0);
  g_assert_cmpuint (wire[3], ==, 0x11);
  g_assert_cmpuint (wire[4], ==, 0x22);
  g_assert_cmpuint (wire[5], ==, 0x33);
  {
    guint8 sum = 0xAA;
    for (gsize i = 0; i < 6; i++)
      sum -= wire[i];
    g_assert_cmpuint (wire[6], ==, sum);
  }
  g_assert_true (goodix53x5_parse_message (wire, len, &cat, &cmd,
                                          &out_payload, &out_len));
  g_assert_cmpuint (cat, ==, GOODIX53X5_CAT_FDT);
  g_assert_cmpuint (cmd, ==, GOODIX53X5_CMD_FDT_DOWN);
  g_assert_cmpuint (out_len, ==, 3);
  g_assert_cmpmem (out_payload, 3, payload, 3);
  g_free (out_payload);
  g_free (wire);
}

static void
test_otp_and_build_config (void)
{
  guint8 otp[32] = { 0 };
  Goodix53x5CalibParams calib;
  guint8 config[256];
  guint16 sum;

  otp[23] = 0x2a;
  otp[17] = 0x30;
  otp[22] = 0x55;
  otp[31] = 0x77;
  otp[25] = 0xe6; /* precomputed for this vector */

  g_assert_true (goodix53x5_parse_otp (otp, sizeof (otp), &calib));
  g_assert_cmpuint (calib.tcode, ==, 43);
  {
    guint diff = (0x30 >> 1) & 0x1f;
    guint tmp = (guint) (diff + 5);
    guint tmp2 = (tmp * 0x32u) >> 4;
    g_assert_cmpuint (calib.delta_fdt, ==, tmp2 / 5);
    g_assert_cmpuint (calib.delta_down, ==, tmp2 / 3);
    g_assert_cmpuint (calib.delta_up, ==, tmp2 / 3 - 2);
  }
  /* dac_h = ((otp[17]<<8 ^ otp[22]) & 0x1ff); dac_l = (((otp[17]&0x40)<<2) ^ otp[31]) */
  g_assert_cmpuint (calib.dac_h, ==, ((0x30u << 8 ^ 0x55) & 0x1ff));
  g_assert_cmpuint (calib.dac_l, ==, (((0x30u & 0x40u) << 2) ^ 0x77));


  goodix53x5_build_config (&calib, config);
  /* Patches are observable in the shared checksum invariant: the
   * 0xa5a5-seeded sum over all words (including the trailing checksum)
   * must be 0 mod 2^16 after fix_config_checksum. */
  sum = 0xa5a5;
  for (gsize i = 0; i + 2 <= 256; i += 2)
    sum = (guint16) (sum + GUINT16_FROM_LE (*(guint16 *) (config + i)));
  g_assert_cmpuint (sum, ==, 0);
  /* Section 2 DELTA_DOWN entry (tag 0x82) carries ((delta_down<<8)|0x80). */
  /* Sections 2/3/4 tcode entries (tag 0x5c) carry calib.tcode. */
  {
    GByteArray *ba = g_byte_array_new_take (g_memdup (config, 256), 256);
    for (guint sec = 2; sec <= 4; sec++)
      {
        gint off = goodix_tls_config_find_entry (ba, sec, GOODIX53X5_CFG_TCODE_TAG);
        g_assert_cmpint (off, >=, 0);
        g_assert_cmpuint (GUINT16_FROM_LE (*(guint16 *) (ba->data + off)),
                          ==, calib.tcode);
      }
    g_byte_array_free (ba, TRUE);
  }
  /* Section 2 DELTA_DOWN entry (tag 0x82) carries ((delta_down<<8)|0x80). */
  {
    GByteArray *ba = g_byte_array_new_take (g_memdup (config, 256), 256);
    gint off = goodix_tls_config_find_entry (ba, 2, GOODIX53X5_CFG_DELTA_DOWN_TAG);
    g_assert_cmpint (off, >=, 0);
    g_assert_cmpuint (GUINT16_FROM_LE (*(guint16 *) (ba->data + off)),
                      ==, (guint16) ((calib.delta_down << 8) | 0x80));
    g_byte_array_free (ba, TRUE);
  }
  g_assert_true (memcmp (config, goodix53x5_default_config, 1) == 0);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/goodix53x5/geometry", test_geometry_constants);
  g_test_add_func ("/goodix53x5/unpack_group", test_unpack_group_matches_shared);
  g_test_add_func ("/goodix53x5/decode_image", test_decode_image_roundtrip);
  g_test_add_func ("/goodix53x5/encode_decode", test_encode_decode_message);
  g_test_add_func ("/goodix53x5/otp_config", test_otp_and_build_config);
  return g_test_run ();
}
