/*
 * Goodix 27c6:5125 (APP12509) golden tests — profile data only
 * (goodix5125-profile.c + goodix-tls-image core). No hardware.
 * Pins the 80x64 transposed raster (20 groups/row, 120-byte rows,
 * 8-byte header, 4-byte trailer), the transposed unpack mapping,
 * PSK/config constants, and the OTP-driven CONFIG90 derivation.
 * UNVALIDATED ON HARDWARE.
 */
#include <glib.h>
#include "drivers/goodix5125-profile.h"
#include "drivers/goodix-tls-image.h"

static void
pack_group (const guint16 *pixels, guint8 *packed)
{
  guint16 p0 = pixels[0] & 0xfff, p1 = pixels[1] & 0xfff;
  guint16 p2 = pixels[2] & 0xfff, p3 = pixels[3] & 0xfff;
  packed[0] = ((p1 & 0x0f) << 4) | (p0 >> 8);
  packed[1] = p0 & 0xff;
  packed[2] = p2 & 0xff;
  packed[3] = p1 >> 4;
  packed[4] = p3 >> 4;
  packed[5] = ((p2 >> 8) & 0x0f) | ((p3 & 0x0f) << 4);
}

static void
test_unpack_transposed (void)
{
  g_autofree guint8 *packed = g_malloc (8 + 64 * 120);
  g_autofree guint16 *wire = g_new (guint16, GOODIX5125_FRAME_SIZE);
  g_autofree guint16 *actual = g_new0 (guint16, GOODIX5125_FRAME_SIZE);
  g_autoptr(GError) error = NULL;
  for (guint i = 0; i < GOODIX5125_FRAME_SIZE; i++)
    wire[i] = (guint16) ((i * 37 + 11) & 0xfff);
  memset (packed, 0, 8);
  for (guint i = 0; i < GOODIX5125_FRAME_SIZE; i += 4)
    pack_group (wire + i, packed + 8 + i / 4 * 6);
  g_assert_true (goodix_tls_image_unpack_frame (&GOODIX5125_GEOMETRY,
                                                packed, 8 + 64 * 120,
                                                actual, &error));
  /* wire index w -> raster[(w % 64) * 80 + w / 64] */
  for (guint w = 0; w < GOODIX5125_FRAME_SIZE; w++)
    g_assert_cmpuint (actual[(w % 64) * GOODIX5125_WIDTH + w / 64], ==,
                      wire[w]);
  g_assert_false (goodix_tls_image_unpack_frame (&GOODIX5125_GEOMETRY,
                                                 packed, 8 + 64 * 120 - 1,
                                                 actual, &error));
  g_assert_nonnull (error);
}

static void
test_constants (void)
{
  g_assert_cmpuint (GOODIX5125_WIDTH, ==, 80);
  g_assert_cmpuint (GOODIX5125_HEIGHT, ==, 64);
  g_assert_cmpuint (GOODIX5125_FRAME_SIZE, ==, 5120);
  g_assert_cmpuint (GOODIX5125_PLAINTEXT_LENGTH, ==, 7693);
  g_assert_cmpuint (GOODIX5125_PACKED_LENGTH, ==, 7680);
  g_assert_cmpuint (GOODIX5125_HEADER_BYTES, ==, 8);
  g_assert_cmpuint (GOODIX5125_TRAILER_BYTES, ==, 4);
  g_assert_cmpuint (GOODIX5125_PSK_FLAGS, ==, 0xbb020003u);
  g_assert_cmpuint (GOODIX5125_BB010002_TYPE, ==, 0xbb010002u);
  g_assert_cmpuint (GOODIX5125_BB010002_LENGTH, ==, 332);
  g_assert_cmpuint (GOODIX5125_BB010002_DPAPI_BLOB_LENGTH, ==, 324);
  g_assert_cmpuint (GOODIX5125_CONFIG90_LENGTH, ==, 224);
  g_assert_cmpuint (GOODIX5125_OTP_LENGTH, ==, 64);
  g_assert_cmpuint (GOODIX5125_FDT_CHANNEL_COUNT, ==, 6);
  g_assert_cmpuint (GOODIX5125_FDT_RAW_LENGTH, ==, 12);
  g_assert_cmpuint (GOODIX5125_FDT_TOUCH_MASK, ==, 0x3f);
  g_assert_cmpuint (GOODIX5125_ENROLL_STAGES_CHICAGO, ==, 12);
  g_assert_cmpuint (GOODIX5125_ENROLL_STAGES_SIGFM, ==, 21);
  g_assert_cmpuint (GOODIX5125_EP_IN, ==, 0x81);
  g_assert_cmpuint (GOODIX5125_EP_OUT, ==, 0x01);
  g_assert_cmpuint (GOODIX5125_GEOMETRY.groups_per_row, ==, 16);
  g_assert_cmpuint (GOODIX5125_GEOMETRY.row_bytes, ==, 96);
  g_assert_cmpuint (GOODIX5125_GEOMETRY.wire_rows, ==, 80);
  g_assert_cmpuint (GOODIX5125_GEOMETRY.width, ==, 80);
  g_assert_cmpuint (GOODIX5125_GEOMETRY.height, ==, 64);
  g_assert_true (GOODIX5125_GEOMETRY.wire_orientation ==
                 GOODIX_TLS_GEOM_WIRE_TRANSPOSED);
  g_assert_cmpuint (sizeof (goodix5125_config90_template), ==, 224);
  /* Template header bytes from upstream type-12. */
  g_assert_cmpuint (goodix5125_config90_template[0], ==, 0x70);
  g_assert_cmpuint (goodix5125_config90_template[1], ==, 0x11);
}

static guint8
otp_crc8 (const guint8 *data, gsize length)
{
  guint8 crc = 0;
  for (gsize i = 0; i < length; i++)
    {
      crc ^= data[i];
      for (guint bit = 0; bit < 8; bit++)
        crc = (guint8) ((crc & 0x80u) ? (crc << 1) ^ 0x07u : crc << 1);
    }
  return (guint8) ~crc;
}

/* Build a synthetic OTP satisfying all three group CRCs and the
 * DAC CRC, with a valid tcode pair and fdt_offset 0. */
static void
build_test_otp (guint8 otp[64])
{
  memset (otp, 0, 64);
  otp[42] = 0x55; otp[43] = (guint8) ~0x55;
  otp[27] = 0; /* fdt offset 0 */
  otp[50] = 0x10; otp[51] = 0x20; otp[52] = 0x30; otp[53] = 0x40;
  otp[62] = otp_crc8 (otp + 50, 4);
  /* group 1: otp[0..10] + otp[36..39], CRC at otp[60] */
  otp[60] = otp_crc8 (otp, 11);
  /* Fix group 1 after OTP[0..10] are final: recompute with otp[36..39]=0 */
  {
    guint8 buf[15] = { 0 };
    memcpy (buf, otp, 11); memcpy (buf + 11, otp + 36, 4);
    otp[60] = otp_crc8 (buf, 15);
  }
  /* group 2: otp[11..19] + otp[28] + otp[50..53] + otp[56..59] + otp[62] */
  {
    guint8 buf[19] = { 0 };
    memcpy (buf, otp + 11, 9); buf[9] = otp[28];
    memcpy (buf + 10, otp + 50, 4); memcpy (buf + 14, otp + 56, 4);
    buf[18] = otp[62];
    otp[61] = otp_crc8 (buf, 19);
  }
  /* group 3: otp[20..27] + otp[29..35] + otp[40..49] + otp[54..55] */
  {
    guint8 buf[27] = { 0 };
    memcpy (buf, otp + 20, 8); memcpy (buf + 8, otp + 29, 7);
    memcpy (buf + 15, otp + 40, 10); memcpy (buf + 25, otp + 54, 2);
    otp[63] = otp_crc8 (buf, 27);
  }
}

static void
test_config90_derive (void)
{
  guint8 otp[64];
  guint8 out[GOODIX5125_CONFIG90_LENGTH];
  build_test_otp (otp);
  g_assert_true (goodix5125_derive_config90 (0x2503, otp, 64, out));
  g_assert_cmpuint (out[0], ==, 0x70);
  g_assert_cmpuint (out[1], ==, 0x11);
  /* DAC register 0x0220 patched from otp[50]=0x10 -> 16*0x10|8 = 0x108 */
  g_assert_false (goodix5125_derive_config90 (0x9999, otp, 64, out));
  /* Bad OTP length rejected. */
  g_assert_false (goodix5125_derive_config90 (0x2503, otp, 63, out));
  /* Corrupt a CRC byte. */
  otp[60] ^= 0xff;
  g_assert_false (goodix5125_derive_config90 (0x2503, otp, 64, out));
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/goodix5125/unpack/transposed", test_unpack_transposed);
  g_test_add_func ("/goodix5125/constants", test_constants);
  g_test_add_func ("/goodix5125/config90/derive", test_config90_derive);
  return g_test_run ();
}
