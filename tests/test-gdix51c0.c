/*
 * Goodix GDIX51C0 golden tests — profile data only
 * (gdix51c0-profile.c + goodix-tls-image core). No hardware.
 * Pins: outer-header / command framing (checksum sums to 0xaa,
 * 0x88 null-checksum exception), geometry constants and the
 * transposed 80x64 unpack (stream n -> image[(n % 64) * 80 + n / 64]),
 * PSK/cipher/identity constants, and 1%/99% percentile stretch.
 * UNVALIDATED ON HARDWARE.
 */
#include <glib.h>
#include "drivers/gdix51c0-profile.h"
#include "drivers/goodix-tls-image.h"

static void
pack_group (const guint16 *pixels, guint8 packed[6])
{
  guint16 p0 = pixels[0] & 0xfff, p1 = pixels[1] & 0xfff;
  guint16 p2 = pixels[2] & 0xfff, p3 = pixels[3] & 0xfff;
  packed[0] = (guint8) (((p1 & 0x0f) << 4) | (p0 >> 8));
  packed[1] = (guint8) (p0 & 0xff);
  packed[2] = (guint8) (p2 & 0xff);
  packed[3] = (guint8) (p1 >> 4);
  packed[4] = (guint8) (p3 >> 4);
  packed[5] = (guint8) (((p2 >> 8) & 0x0f) | ((p3 & 0x0f) << 4));
}

static void
test_constants (void)
{
  g_assert_cmpstr (GDIX51C0_ACPI_ID, ==, "GDIX51C0");
  g_assert_cmpuint (GDIX51C0_CHIP_ID, ==, 0x2504u);
  g_assert_cmpuint (GDIX51C0_SENSOR_TYPE, ==, 12u);
  g_assert_cmpuint (GDIX51C0_OTP_LENGTH, ==, 64u);
  g_assert_cmpuint (GDIX51C0_WIDTH, ==, 80u);
  g_assert_cmpuint (GDIX51C0_HEIGHT, ==, 64u);
  g_assert_cmpuint (GDIX51C0_FRAME_PIXELS, ==, 5120u);
  g_assert_cmpuint (GDIX51C0_PACKED_LENGTH, ==, 7680u);
  g_assert_cmpuint (GDIX51C0_PSK_LEN, ==, 32u);
  g_assert_cmpstr (GDIX51C0_PSK_IDENTITY, ==, "Client_identity");
  g_assert_cmpstr (GDIX51C0_TLS_CIPHER, ==, "PSK-AES128-GCM-SHA256");
  g_assert_cmpuint (GDIX51C0_ENROLL_STAGES, ==, 12u);
  g_assert_cmpuint (GDIX51C0_SPI_SPEED_HZ, ==, 10000000u);
  g_assert_cmpuint (GDIX51C0_SPI_MODE, ==, 0u);
  g_assert_cmpuint (GDIX51C0_SPI_CHUNK, ==, 2048u);
  g_assert_cmpuint (GDIX51C0_CMD_NAV, ==, 0x50u);
  g_assert_cmpuint (GDIX51C0_CMD_FDT_DOWN, ==, 0x32u);
  g_assert_cmpuint (GDIX51C0_CMD_FDT_UP, ==, 0x34u);
  g_assert_cmpuint (GDIX51C0_CMD_FDT_MANUAL, ==, 0x36u);
  g_assert_cmpuint (GDIX51C0_CMD_IMAGE_T0, ==, 0x20u);
  g_assert_cmpuint (GDIX51C0_CMD_IMAGE_T1, ==, 0x22u);
  g_assert_cmpuint (GDIX51C0_CMD_TLS_SERVER_INIT, ==, 0xd0u);
  g_assert_cmpuint (GDIX51C0_CMD_TLS_ESTABLISHED, ==, 0xd4u);
  g_assert_cmpuint (GDIX51C0_PKT_WRITE, ==, 0xa0u);
  g_assert_cmpuint (GDIX51C0_PKT_READ, ==, 0xb0u);
  g_assert_cmpuint (GDIX51C0_GEOMETRY.groups_per_row, ==, 16u);
  g_assert_cmpuint (GDIX51C0_GEOMETRY.row_bytes, ==, 96u);
  g_assert_cmpuint (GDIX51C0_GEOMETRY.wire_rows, ==, 80u);
  g_assert_cmpuint (GDIX51C0_GEOMETRY.header_bytes, ==, 0u);
  g_assert_true (GDIX51C0_GEOMETRY.wire_orientation ==
                 GOODIX_TLS_GEOM_WIRE_TRANSPOSED);
}

static void
test_outer_header (void)
{
  guint8 hdr[4];
  guint8 type;
  guint16 len;
  g_assert_true (gdix51c0_build_outer_header (GDIX51C0_PKT_WRITE, 5, hdr));
  g_assert_cmphex (hdr[0], ==, 0xa0);
  g_assert_cmphex (hdr[1], ==, 5);
  g_assert_cmphex (hdr[2], ==, 0);
  g_assert_cmphex (hdr[3], ==, 0xa5);
  g_assert_true (gdix51c0_parse_outer_header (hdr, &type, &len));
  g_assert_cmphex (type, ==, 0xa0);
  g_assert_cmpuint (len, ==, 5);
  hdr[3] ^= 1;
  g_assert_false (gdix51c0_parse_outer_header (hdr, &type, &len));
  g_assert_false (gdix51c0_build_outer_header (0, 0, NULL));
}

static void
test_command_framing (void)
{
  guint8 payload[] = { 0x01, 0x00 };
  guint8 buf[16];
  guint8 cmd;
  const guint8 *pl;
  gsize pl_len;
  gboolean ok;
  gssize n = gdix51c0_build_command (GDIX51C0_CMD_IMAGE_T1, payload,
                                     sizeof (payload), buf, sizeof (buf));
  g_assert_cmpint (n, ==, 6);
  g_assert_cmphex (buf[0], ==, 0x22);
  g_assert_cmphex (buf[1], ==, 3); /* payload + checksum */
  g_assert_cmphex (buf[2], ==, 0);
  g_assert_cmpmem (buf + 3, 2, payload, 2);
  /* Packet bytes sum to 0xaa. */
  {
    guint sum = 0;
    for (gsize i = 0; i < (gsize) n; i++)
      sum += buf[i];
    g_assert_cmpuint (sum & 0xff, ==, 0xaau);
  }
  g_assert_true (gdix51c0_decode_command (buf, (gsize) n, FALSE,
                                          &cmd, &pl, &pl_len, &ok));
  g_assert_true (ok);
  g_assert_cmphex (cmd, ==, 0x22);
  g_assert_cmpuint (pl_len, ==, 2);
  g_assert_cmpmem (pl, 2, payload, 2);
  /* Corrupt checksum: decode fails, ok flag reports bad checksum. */
  buf[5] ^= 0xff;
  g_assert_false (gdix51c0_decode_command (buf, (gsize) n, FALSE,
                                           &cmd, &pl, &pl_len, &ok));
  g_assert_false (ok);
  /* 0x88 null-checksum accepted only when allowed. */
  buf[5] = 0x88;
  g_assert_false (gdix51c0_decode_command (buf, (gsize) n, FALSE,
                                            &cmd, &pl, &pl_len, &ok));
  g_assert_false (ok);
  g_assert_true (gdix51c0_decode_command (buf, (gsize) n, TRUE,
                                           &cmd, &pl, &pl_len, &ok));
  g_assert_true (ok);
  /* Truncated packet rejected. */
  g_assert_false (gdix51c0_decode_command (buf, 5, FALSE, &cmd, &pl, &pl_len, &ok));
  g_assert_cmpint (gdix51c0_build_command (0x20, payload, 2, buf, 5), ==, -1);
}

static void
test_unpack_transposed (void)
{
  g_autofree guint8 *packed = g_malloc0 (GDIX51C0_PACKED_LENGTH);
  g_autofree guint16 *img = g_new (guint16, GDIX51C0_FRAME_PIXELS);
  guint16 expected[GDIX51C0_FRAME_PIXELS];
  for (guint n = 0; n < GDIX51C0_FRAME_PIXELS; n++)
    expected[n] = (guint16) ((n * 53 + 7) & 0xfff);
  /* Packed stream is sequential by n; decode must transpose. */
  for (guint i = 0; i < GDIX51C0_FRAME_PIXELS; i += 4)
    pack_group (expected + i, packed + (i / 4) * 6);
  g_assert_true (gdix51c0_decode_frame (packed, GDIX51C0_PACKED_LENGTH, img));
  for (guint n = 0; n < GDIX51C0_FRAME_PIXELS; n++)
    {
      guint dst = (n % GDIX51C0_SENSOR_WIDTH) * GDIX51C0_SENSOR_HEIGHT +
                  n / GDIX51C0_SENSOR_WIDTH;
      g_assert_cmpuint (img[dst], ==, expected[n]);
    }
  /* Wrong length rejected. */
  g_assert_false (gdix51c0_decode_frame (packed, GDIX51C0_PACKED_LENGTH - 1, img));
  g_assert_false (gdix51c0_decode_frame (NULL, GDIX51C0_PACKED_LENGTH, img));
}

static void
test_frame_to_8bit (void)
{
  g_autofree guint16 *img = g_new (guint16, GDIX51C0_FRAME_PIXELS);
  g_autofree guint8 *dst = g_new (guint8, GDIX51C0_FRAME_PIXELS);
  for (guint i = 0; i < GDIX51C0_FRAME_PIXELS; i++)
    img[i] = (guint16) (i * 4095 / (GDIX51C0_FRAME_PIXELS - 1));
  gdix51c0_frame_to_8bit (img, 2, dst);
  g_assert_cmpuint (dst[0], ==, 0);
  g_assert_cmpuint (dst[GDIX51C0_FRAME_PIXELS - 1], ==, 255);
  /* Monotonic non-decreasing ramp. */
  for (guint i = 1; i < GDIX51C0_FRAME_PIXELS; i++)
    g_assert_true (dst[i] >= dst[i - 1]);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/gdix51c0/constants", test_constants);
  g_test_add_func ("/gdix51c0/outer_header", test_outer_header);
  g_test_add_func ("/gdix51c0/command_framing", test_command_framing);
  g_test_add_func ("/gdix51c0/unpack_transposed", test_unpack_transposed);
  g_test_add_func ("/gdix51c0/frame_to_8bit", test_frame_to_8bit);
  return g_test_run ();
}
