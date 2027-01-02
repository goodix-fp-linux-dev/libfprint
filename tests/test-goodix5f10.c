/*
 * Goodix 27c6:5f10 (GF3206 "MilanG") golden tests.
 *
 * Profile data only (goodix5f10-profile.c + shared goodix-tls-*
 * cores); no hardware is involved. Pins the transposed 176x54
 * geometry (8-byte header, 13 groups + 2 tail pixels per 84-byte
 * row, 4-byte trailer), the original PSK/config/FDT bytes, and the
 * core's transposed unpack mapping.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <glib.h>

#include "drivers/goodix5f10-profile.h"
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

/* Pack a 54-pixel wire row: 13 groups of 4 pixels (78 bytes) plus a
 * 4-byte tail group yielding 2 pixels at bytes 78..81. */
static void
pack_row (const guint16 *pixels, guint8 *row)
{
  for (guint c = 0; c < 52; c += 4)
    pack_group (pixels + c, row + c / 4 * 6);
  /* tail: pixel 52 from bytes 78 (low nibble) / 79, pixel 53 from
   * byte 81 << 4 | byte 78 >> 4 */
  row[78] = ((pixels[53] & 0x0f) << 4) | (pixels[52] >> 8);
  row[79] = pixels[52] & 0xff;
  row[80] = 0xee; /* unused dummy byte */
  row[81] = pixels[53] >> 4;
  row[82] = 0;
  row[83] = 0;
}

static void
test_unpack_frame (void)
{
  g_autofree guint8 *packed = g_malloc (GOODIX5F10_RAW_FRAME_SIZE);
  g_autofree guint16 *wire = g_new (guint16, GOODIX5F10_FRAME_SIZE);
  g_autofree guint16 *actual = g_new0 (guint16, GOODIX5F10_FRAME_SIZE);
  g_autoptr(GError) error = NULL;

  /* wire[wire_row * 54 + c] is the pixel at output (x=c, y=wire_row)
   * after transposition. */
  for (guint i = 0; i < GOODIX5F10_FRAME_SIZE; i++)
    wire[i] = (guint16) ((i * 37 + 11) & 0xfff);

  memset (packed, 0, GOODIX5F10_HEADER_BYTES);
  for (guint r = 0; r < GOODIX5F10_WIDTH; r++)
    pack_row (wire + r * GOODIX5F10_ROW_PIXELS,
              packed + GOODIX5F10_HEADER_BYTES + r * GOODIX5F10_ROW_STRIDE);
  memset (packed + GOODIX5F10_PACKED_SIZE, 0xa5, 4);

  g_assert_true (goodix_tls_image_unpack_frame (&GOODIX5F10_GEOMETRY,
                                                packed,
                                                GOODIX5F10_PACKED_SIZE,
                                                actual, &error));
  for (guint r = 0; r < GOODIX5F10_WIDTH; r++)
    for (guint c = 0; c < GOODIX5F10_ROW_PIXELS; c++)
      g_assert_cmpuint (actual[c * GOODIX5F10_WIDTH + r], ==,
                        wire[r * GOODIX5F10_ROW_PIXELS + c]);

  g_assert_false (goodix_tls_image_unpack_frame (&GOODIX5F10_GEOMETRY,
                                                 packed,
                                                 GOODIX5F10_PACKED_SIZE - 1,
                                                 actual, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_false (goodix_tls_image_unpack_frame (&GOODIX5F10_GEOMETRY,
                                                 packed,
                                                 GOODIX5F10_RAW_FRAME_SIZE,
                                                 actual, &error));
  g_assert_nonnull (error);
}

static void
test_crop_transpose_mapping (void)
{
  /* Full-frame crop (crop 0,0, stripe == image): u16 crop >>0
   * clamps to 255; verify the transposed frame layout end-to-end. */
  g_autofree guint16 *src = g_new (guint16, GOODIX5F10_FRAME_SIZE);
  g_autofree guint8 *stripe = g_new (guint8, GOODIX5F10_FRAME_SIZE);

  for (guint i = 0; i < GOODIX5F10_FRAME_SIZE; i++)
    src[i] = (guint16) ((i * 37 + 11) & 0xfff);
  goodix_tls_image_crop_stripe_u16 (&GOODIX5F10_GEOMETRY, src, stripe);
  for (guint i = 0; i < GOODIX5F10_FRAME_SIZE; i++)
    g_assert_cmpuint (stripe[i], ==, (guint8) MIN (src[i], 255));
}

static void
test_config_and_constants (void)
{
  g_assert_cmpuint (GOODIX5F10_WIDTH, ==, 176);
  g_assert_cmpuint (GOODIX5F10_HEIGHT, ==, 54);
  g_assert_cmpuint (GOODIX5F10_PACKED_SIZE, ==, 8 + 176 * 84);
  g_assert_cmpuint (GOODIX5F10_RAW_FRAME_SIZE, ==, GOODIX5F10_PACKED_SIZE + 4);
  g_assert_cmpuint (GOODIX5F10_CONFIG_LEN, ==, 224);
  g_assert_cmpuint (sizeof (goodix5f10_config), ==, 224);
  g_assert_cmpuint (goodix5f10_config[0], ==, 0x30);
  g_assert_cmpuint (goodix5f10_config[222], ==, 0xcd);
  g_assert_cmpuint (goodix5f10_config[223], ==, 0xcd);

  g_assert_cmpuint (GOODIX5F10_GEOMETRY.groups_per_row, ==, 13);
  g_assert_cmpuint (GOODIX5F10_GEOMETRY.tail_pixel_count, ==, 2);
  g_assert_cmpuint (GOODIX5F10_GEOMETRY.tail_byte_offsets[0], ==, 78);
  g_assert_cmpuint (GOODIX5F10_GEOMETRY.tail_byte_offsets[1], ==, 79);
  g_assert_cmpuint (GOODIX5F10_GEOMETRY.tail_byte_offsets[3], ==, 81);
  g_assert_cmpuint (GOODIX5F10_GEOMETRY.row_bytes, ==, 84);
  g_assert_cmpuint (GOODIX5F10_GEOMETRY.wire_rows, ==, 176);
  g_assert_cmpuint (GOODIX5F10_GEOMETRY.header_bytes, ==, 8);
  g_assert_cmpuint (GOODIX5F10_GEOMETRY.trailer_bytes, ==, 4);
  g_assert_cmpuint (GOODIX5F10_GEOMETRY.width, ==, 176);
  g_assert_cmpuint (GOODIX5F10_GEOMETRY.height, ==, 54);
  g_assert_true (GOODIX5F10_GEOMETRY.wire_orientation ==
                 GOODIX_TLS_GEOM_WIRE_TRANSPOSED);

  g_assert_cmphex (GOODIX5F10_PSK_FLAGS, ==, 0xbb020003u);
  g_assert_cmpuint (GOODIX5F10_RESET_NUMBER, ==, 1024);
  g_assert_cmpstr (GOODIX5F10_FIRMWARE_VERSION, ==, "GF_ST411SEC_APP_");
  g_assert_cmpuint (GOODIX5F10_INTERFACE, ==, 0);
  g_assert_cmpuint (GOODIX5F10_EP_IN, ==, 0x81);
  g_assert_cmpuint (GOODIX5F10_EP_OUT, ==, 0x01);

  g_assert_cmpuint (sizeof (goodix5f10_psk_0), ==, GOODIX5F10_PSK_LEN);
  g_assert_cmpuint (goodix5f10_psk_0[0], ==, 0xb5);
  g_assert_cmpuint (goodix5f10_psk_0[31], ==, 0x89);
}

static void
test_fdt_payloads (void)
{
  static const guint8 expected_mode[] = {
    0x0d, 0x01, 0x80, 0xa0, 0x80, 0x93, 0x80, 0x9b, 0x80, 0x94, 0x80, 0x90,
    0x80, 0x8f, 0x80, 0x94, 0x80, 0x8b, 0x80, 0x8a, 0x80, 0x83
  };
  static const guint8 expected_down[] = {
    0x01, 0x80, 0xb9, 0x80, 0xb4, 0x80, 0xb5, 0x80, 0xaf, 0x80, 0xb4,
    0x80, 0xac, 0x80, 0xb2, 0x80, 0xa7, 0x80, 0xab, 0x80, 0xa5
  };
  static const guint8 expected_up[] = {
    0x01, 0x80, 0xa0, 0x80, 0x93, 0x80, 0x9b, 0x80, 0x94, 0x80, 0x90,
    0x80, 0x8f, 0x80, 0x94, 0x80, 0x8b, 0x80, 0x8a, 0x80, 0x83
  };

  g_assert_cmpuint (sizeof (goodix5f10_fdt_mode), ==, sizeof (expected_mode));
  g_assert_cmpmem (goodix5f10_fdt_mode, sizeof (expected_mode),
                   expected_mode, sizeof (expected_mode));
  g_assert_cmpuint (sizeof (goodix5f10_fdt_down), ==, sizeof (expected_down));
  g_assert_cmpmem (goodix5f10_fdt_down, sizeof (expected_down),
                    expected_down, sizeof (expected_down));
  g_assert_cmpuint (sizeof (goodix5f10_fdt_up), ==, sizeof (expected_up));
  g_assert_cmpmem (goodix5f10_fdt_up, sizeof (expected_up),
                   expected_up, sizeof (expected_up));
}

static void
test_psk_tlv_layout (void)
{
  guint8 payload[1 + 8 + 32];

  payload[0] = 0x00;
  FP_WRITE_UINT32_LE (payload + 1, GOODIX5F10_PSK_FLAGS);
  FP_WRITE_UINT32_LE (payload + 5, 32);
  memcpy (payload + 9, goodix5f10_psk_0, 32);

  g_assert_cmphex (payload[1], ==, 0x03);
  g_assert_cmphex (payload[4], ==, 0xbb);
  g_assert_cmpmem (payload + 9, 32, goodix5f10_psk_0, 32);
}

int
main (int argc, char *argv[])
{
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/goodix5f10/geometry/unpack-frame",
                   test_unpack_frame);
  g_test_add_func ("/goodix5f10/geometry/crop-transpose-mapping",
                   test_crop_transpose_mapping);
  g_test_add_func ("/goodix5f10/config-and-constants",
                   test_config_and_constants);
  g_test_add_func ("/goodix5f10/fdt-payloads", test_fdt_payloads);
  g_test_add_func ("/goodix5f10/psk-tlv-layout", test_psk_tlv_layout);

  return g_test_run ();
}
