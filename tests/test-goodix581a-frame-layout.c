/* Goodix 27c6:581a frame layout and OTP unit tests */

#include <glib.h>
#include <string.h>

#include "drivers/goodixtls/goodix581a.h"

static guint16
compute_cfg_checksum (const guint8 cfg[256])
{
  guint32 sum = 0xa5a5u;

  for (gsize off = 0; off < 254; off += 2)
    sum += (guint32) cfg[off] | ((guint32) cfg[off + 1] << 8);

  return (guint16) (0u - sum);
}

static void
assert_dac_bytes (const guint8 *buf, gsize offset, const guint8 expected[4])
{
  for (gsize i = 0; i < 4; i++)
    {
      g_assert_cmphex (buf[offset + i * 2], ==, expected[i]);
      g_assert_cmphex (buf[offset + i * 2 + 1], ==, 0x00);
    }
}

static void
test_stream_to_image_index (void)
{
  g_assert_cmpuint (GOODIX_581A_WIDTH, ==, GOODIX_581A_STREAM_COLUMNS);
  g_assert_cmpuint (GOODIX_581A_HEIGHT, ==, GOODIX_581A_STREAM_ROWS);
  g_assert_cmpuint (GOODIX_581A_FRAME_SIZE, ==,
                    GOODIX_581A_STREAM_ROWS * GOODIX_581A_STREAM_COLUMNS);

  /* Stream samples advance down each 64-pixel column before the next column. */
  g_assert_cmpuint (goodix_581a_stream_to_image_index (0), ==, 0);
  g_assert_cmpuint (goodix_581a_stream_to_image_index (1), ==,
                    GOODIX_581A_WIDTH);
  g_assert_cmpuint (goodix_581a_stream_to_image_index (63), ==,
                    63 * GOODIX_581A_WIDTH);
  g_assert_cmpuint (goodix_581a_stream_to_image_index (64), ==, 1);
  g_assert_cmpuint (goodix_581a_stream_to_image_index (5119), ==,
                    GOODIX_581A_FRAME_SIZE - 1);
}

static void
test_otp_ft_and_config_roundtrip (void)
{
  /* Captured from a working Windows GM168 (FT + MT calibrated). */
  static const guint8 ft_otp[64] = {
    0x4e, 0x52, 0x30, 0x50, 0x54, 0x2e, 0x00, 0x00,
    0x19, 0x7f, 0x69, 0xac, 0x76, 0xdb, 0x9c, 0x09,
    0x08, 0xa3, 0x70, 0xea, 0x00, 0x00, 0x2b, 0x00,
    0x00, 0x00, 0x00, 0x0c, 0xf0, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x99, 0x00, 0x56, 0xf0,
    0x0c, 0x1d, 0xfa, 0x05, 0x00, 0xfa, 0x87, 0x80,
    0x88, 0x85, 0x87, 0x80, 0x88, 0x85, 0xea, 0x15,
    0x99, 0x66, 0x56, 0xa9, 0x22, 0x3f, 0x2b, 0x44,
  };
  static const guint8 expected_dac[4] = { 0x87, 0x80, 0x88, 0x85 };
  Goodix581aOtpCalib calib;
  guint8 cfg[sizeof (goodix_581a_config)];
  guint8 fdt_down[sizeof (goodix_581a_fdt_down)];
  guint8 fdt_up[sizeof (goodix_581a_fdt_up)];
  guint8 mode1[sizeof (goodix_581a_get_image_mode1)];
  guint8 mode5[sizeof (goodix_581a_get_image_mode5)];
  guint8 p36[sizeof (goodix_581a_payload_36)];

  goodix_581a_decode_otp (ft_otp, &calib);
  g_assert_true (calib.ft_info_valid);
  g_assert_true (calib.ft_dac_valid);
  g_assert_true (calib.mt_info_valid);
  g_assert_true (calib.mt_dac_valid);
  g_assert_cmpint (calib.dac_source, ==, GOODIX_581A_OTP_DAC_FT);
  g_assert_cmpmem (calib.dac, 4, expected_dac, 4);
  g_assert_true (calib.has_tcode_diff);
  g_assert_cmpuint (calib.tcode, ==, 0x100);
  g_assert_cmpuint (calib.diff, ==, 0x19);
  g_assert_true (calib.has_fdt_offset);
  g_assert_cmpuint (calib.fdt_offset, ==, 0);

  /* Start from the pre-patch Wbdi.dll template (diff=0x15, dummy checksum). */
  memcpy (cfg, goodix_581a_config, sizeof (cfg));
  cfg[0xc8] = 0x15;
  cfg[254] = 0xbc;
  cfg[255] = 0xff;
  memcpy (fdt_down, goodix_581a_fdt_down, sizeof (fdt_down));
  memcpy (fdt_up, goodix_581a_fdt_up, sizeof (fdt_up));
  memcpy (mode1, goodix_581a_get_image_mode1, sizeof (mode1));
  memcpy (mode5, goodix_581a_get_image_mode5, sizeof (mode5));
  memcpy (p36, goodix_581a_payload_36, sizeof (p36));

  goodix_581a_apply_otp_to_payloads (&calib,
                                     cfg, sizeof (cfg),
                                     fdt_down, sizeof (fdt_down),
                                     fdt_up, sizeof (fdt_up),
                                     mode1, sizeof (mode1),
                                     mode5, sizeof (mode5),
                                     p36, sizeof (p36));

  g_assert_cmpmem (cfg, sizeof (cfg), goodix_581a_config, sizeof (goodix_581a_config));
  g_assert_cmphex (compute_cfg_checksum (cfg), ==, 0x74a1);
}

static void
test_otp_mt_only_decode_and_patch (void)
{
  /* MT-only unit OTP (FT region zeroed, valid MT_INFO/MT_DAC CRCs and DACs). */
  static const guint8 mt_otp[64] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x59, 0x00,
    0x00, 0x00, 0x00, 0x0c, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x04, 0x35, 0xf9, 0x06, 0x00, 0xf9, 0x8b, 0x85,
    0x8c, 0x87, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5d,
  };
  static const guint8 expected_dac[4] = { 0x8b, 0x85, 0x8c, 0x87 };
  Goodix581aOtpCalib calib;
  guint8 cfg[sizeof (goodix_581a_config)];
  guint8 fdt_down[sizeof (goodix_581a_fdt_down)];
  guint8 fdt_up[sizeof (goodix_581a_fdt_up)];
  guint8 mode1[sizeof (goodix_581a_get_image_mode1)];
  guint8 mode5[sizeof (goodix_581a_get_image_mode5)];
  guint8 p36[sizeof (goodix_581a_payload_36)];

  goodix_581a_decode_otp (mt_otp, &calib);
  g_assert_false (calib.ft_info_valid);
  g_assert_false (calib.ft_dac_valid);
  g_assert_true (calib.mt_info_valid);
  g_assert_true (calib.mt_dac_valid);
  g_assert_cmpint (calib.dac_source, ==, GOODIX_581A_OTP_DAC_MT);
  g_assert_cmpmem (calib.dac, 4, expected_dac, 4);
  g_assert_true (calib.has_tcode_diff);
  g_assert_cmpuint (calib.tcode, ==, 0x100);
  g_assert_cmpuint (calib.diff, ==, 0x16);
  g_assert_true (calib.has_fdt_offset);
  g_assert_cmpuint (calib.fdt_offset, ==, 0);

  memcpy (cfg, goodix_581a_config, sizeof (cfg));
  memcpy (fdt_down, goodix_581a_fdt_down, sizeof (fdt_down));
  memcpy (fdt_up, goodix_581a_fdt_up, sizeof (fdt_up));
  memcpy (mode1, goodix_581a_get_image_mode1, sizeof (mode1));
  memcpy (mode5, goodix_581a_get_image_mode5, sizeof (mode5));
  memcpy (p36, goodix_581a_payload_36, sizeof (p36));

  goodix_581a_apply_otp_to_payloads (&calib,
                                     cfg, sizeof (cfg),
                                     fdt_down, sizeof (fdt_down),
                                     fdt_up, sizeof (fdt_up),
                                     mode1, sizeof (mode1),
                                     mode5, sizeof (mode5),
                                     p36, sizeof (p36));

  g_assert_cmphex (cfg[0xc7], ==, 0x80);
  g_assert_cmphex (cfg[0xc8], ==, 0x16);
  g_assert_cmphex (cfg[254], ==, 0xa4);
  g_assert_cmphex (cfg[255], ==, 0x74);
  g_assert_cmphex (compute_cfg_checksum (cfg), ==, 0x74a4);

  assert_dac_bytes (fdt_down, 2, expected_dac);
  assert_dac_bytes (fdt_down, 26, expected_dac);
  assert_dac_bytes (fdt_up, 2, expected_dac);
  assert_dac_bytes (mode1, 2, expected_dac);
  assert_dac_bytes (mode5, 2, expected_dac);
  assert_dac_bytes (p36, 2, expected_dac);
}

static void
test_otp_fallback_fdt_offset_and_zero (void)
{
  static const guint8 zero_otp[64] = { 0 };
  Goodix581aOtpCalib calib;
  guint8 otp[64] = { 0 };
  guint8 cfg[sizeof (goodix_581a_config)];
  guint8 mode1[sizeof (goodix_581a_get_image_mode1)];

  /* Blank OTP must not clobber defaults with 00 DACs or invalid tcode. */
  goodix_581a_decode_otp (zero_otp, &calib);
  g_assert_cmpint (calib.dac_source, ==, GOODIX_581A_OTP_DAC_NONE);
  g_assert_false (calib.has_tcode_diff);

  memcpy (cfg, goodix_581a_config, sizeof (cfg));
  memcpy (mode1, goodix_581a_get_image_mode1, sizeof (mode1));
  goodix_581a_apply_otp_to_payloads (&calib,
                                     cfg, sizeof (cfg),
                                     NULL, 0, NULL, 0,
                                     mode1, sizeof (mode1),
                                     NULL, 0, NULL, 0);
  g_assert_cmpmem (cfg, sizeof (cfg), goodix_581a_config, sizeof (goodix_581a_config));
  g_assert_cmpmem (mode1, sizeof (mode1),
                   goodix_581a_get_image_mode1, sizeof (goodix_581a_get_image_mode1));

  /* 3-of-4 MT/FT agreement with invalid CRCs recovers mismatched byte, plus
   * FDT offset 2 patches mode2 reg 0x0056 from 0x2004 to 0x2006.
   */
  otp[0x1b] = 0x56; /* 0x56 -> bits[1:0]=2, bits[5:4]=1, ~bits[3:2]=2 -> 2 */
  otp[0x2e] = 0x90;
  otp[0x2f] = 0x93;
  otp[0x30] = 0x96;
  otp[0x31] = 0x84;
  otp[0x32] = 0x90;
  otp[0x33] = 0x20; /* single corrupt FT byte */
  otp[0x34] = 0x96;
  otp[0x35] = 0x84;
  otp[0x16] = 0xff; /* break CRCs */
  otp[0x3d] = 0xff;
  otp[0x3e] = 0xff;
  otp[0x3f] = 0xff;

  goodix_581a_decode_otp (otp, &calib);
  g_assert_false (calib.ft_info_valid);
  g_assert_false (calib.ft_dac_valid);
  g_assert_false (calib.mt_info_valid);
  g_assert_false (calib.mt_dac_valid);
  g_assert_cmpint (calib.dac_source, ==, GOODIX_581A_OTP_DAC_FALLBACK);
  g_assert_cmphex (calib.dac[0], ==, 0x90);
  g_assert_cmphex (calib.dac[1], ==, (0x90 + 0x96 + 0x84) / 3);
  g_assert_cmphex (calib.dac[2], ==, 0x96);
  g_assert_cmphex (calib.dac[3], ==, 0x84);
  g_assert_true (calib.has_fdt_offset);
  g_assert_cmpuint (calib.fdt_offset, ==, 2);

  goodix_581a_apply_otp_to_payloads (&calib,
                                     cfg, sizeof (cfg),
                                     NULL, 0, NULL, 0,
                                     mode1, sizeof (mode1),
                                     NULL, 0, NULL, 0);
  g_assert_cmphex (cfg[0xb3], ==, 0x06);
  g_assert_cmphex (cfg[0xb4], ==, 0x20);
  g_assert_cmphex (compute_cfg_checksum (cfg), ==,
                   (guint16) (cfg[254] | ((guint16) cfg[255] << 8)));
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/goodix581a/stream-to-image-index",
                   test_stream_to_image_index);
  g_test_add_func ("/goodix581a/otp-ft-and-config-roundtrip",
                   test_otp_ft_and_config_roundtrip);
  g_test_add_func ("/goodix581a/otp-mt-only-decode-and-patch",
                   test_otp_mt_only_decode_and_patch);
  g_test_add_func ("/goodix581a/otp-fallback-fdt-offset-and-zero",
                   test_otp_fallback_fdt_offset_and_zero);

  return g_test_run ();
}
