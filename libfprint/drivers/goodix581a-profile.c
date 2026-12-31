/*
 * Goodix 27c6:581a (Xiaomi GM168) — static profile data.
 * See goodix581a-profile.h.
 *
 * Config blob, FDT/mode payloads and OTP decoding ported verbatim from
 * the community goodixtls581a driver (PR #48). UNVALIDATED ON HARDWARE.
 */

#include "goodix581a-profile.h"

#include <string.h>

/* Wire layout: the packed stream is sequential 6-byte groups of 4
 * samples. Framed as 80 wire rows of 96 bytes (16 groups = 64
 * samples), wire row r holds physical column x=r at positions
 * y=0..63. With width=80 the core's transposed write
 * image[pos*80 + wire_y] lands exactly on physical row-major order
 * (y*80+x), matching goodix_581a_decode_frame() /
 * goodix_581a_stream_to_image_index() in the fork. The 4-byte footer
 * follows the packed frame and is skipped by callers. */
const GoodixTlsImageGeometry GOODIX581A_GEOMETRY = {
  .packed_group_bytes = 6,
  .pixels_per_group = 4,
  .groups_per_row = 16,
  .tail_pixel_count = 0,
  .tail_byte_offsets = { 0xff, 0xff, 0xff, 0xff },
  .row_bytes = 96,
  .wire_rows = 80,
  .header_bytes = 0,
  .trailer_bytes = 4,
  .width = GOODIX581A_WIDTH,
  .height = GOODIX581A_HEIGHT,
  .wire_orientation = GOODIX_TLS_GEOM_WIRE_TRANSPOSED,
  .input_kind = GOODIX_TLS_INPUT_U16_FLATFIELD,
  .squash_shift = 0,
  .crop_x = 0,
  .crop_y = 0,
  .stripe_width = GOODIX581A_WIDTH,
  .stripe_height = GOODIX581A_HEIGHT,
  .stripe_transpose = FALSE,
  .stack_step = 0,
};

gboolean
goodix581a_unpack_frame (const guint8 *packed,
                         gsize         packed_len,
                         guint16      *image,
                         GError      **error)
{
  return goodix_tls_image_unpack_frame (&GOODIX581A_GEOMETRY,
                                        packed, packed_len, image, error);
}

/* Xiaomi GM168 256-byte authentic hardware configuration table */
const guint8 goodix581a_config[GOODIX581A_CONFIG_LEN] = {
  0x58, 0x11, 0x60, 0x71, 0x2c, 0x9d, 0x2c, 0xc9, 0x1c, 0xe5, 0x18, 0xfd, 0x00, 0xfd, 0x00, 0xfd,
  0x03, 0xba, 0x00, 0x01, 0x80, 0xca, 0x00, 0x04, 0x00, 0x84, 0x00, 0xc0, 0xb3, 0x86, 0x00, 0xbb,
  0xc4, 0x88, 0x00, 0xba, 0xba, 0x8a, 0x00, 0xb2, 0xb2, 0x8c, 0x00, 0xaa, 0xaa, 0x8e, 0x00, 0xc1,
  0xc1, 0x90, 0x00, 0xbb, 0xbb, 0x92, 0x00, 0xb1, 0xb1, 0x94, 0x00, 0x00, 0xa8, 0x96, 0x00, 0x00,
  0xb6, 0x98, 0x00, 0x00, 0x00, 0x9a, 0x00, 0x00, 0x00, 0xd2, 0x00, 0x00, 0x00, 0xd4, 0x00, 0x00,
  0x00, 0xd6, 0x00, 0x00, 0x00, 0xd8, 0x00, 0x00, 0x00, 0x50, 0x00, 0x01, 0x05, 0xd0, 0x00, 0x00,
  0x00, 0x70, 0x00, 0x00, 0x00, 0x72, 0x00, 0x78, 0x56, 0x74, 0x00, 0x34, 0x12, 0x20, 0x00, 0x10,
  0x40, 0x2a, 0x01, 0x02, 0x04, 0x22, 0x00, 0x01, 0x20, 0x24, 0x00, 0x32, 0x00, 0x80, 0x00, 0x01,
  0x00, 0x5c, 0x00, 0x80, 0x00, 0x56, 0x00, 0x24, 0x20, 0x58, 0x00, 0x03, 0x00, 0x32, 0x00, 0x0c,
  0x02, 0x66, 0x00, 0x00, 0x02, 0x7c, 0x00, 0x00, 0x58, 0x82, 0x00, 0x80, 0x15, 0x2a, 0x01, 0x82,
  0x03, 0x22, 0x00, 0x01, 0x20, 0x24, 0x00, 0x14, 0x00, 0x80, 0x00, 0x01, 0x00, 0x5c, 0x00, 0x00,
  0x01, 0x56, 0x00, 0x04, 0x20, 0x58, 0x00, 0x03, 0x00, 0x32, 0x00, 0x0c, 0x02, 0x66, 0x00, 0x00,
  0x02, 0x7c, 0x00, 0x00, 0x58, 0x82, 0x00, 0x80, 0x19, 0x2a, 0x01, 0x08, 0x00, 0x5c, 0x00, 0x00,
  0x01, 0x54, 0x00, 0x00, 0x01, 0x62, 0x00, 0x08, 0x04, 0x64, 0x00, 0x10, 0x00, 0x66, 0x00, 0x00,
  0x02, 0x7c, 0x00, 0x00, 0x58, 0x2a, 0x01, 0x08, 0x00, 0x5c, 0x00, 0x00, 0x01, 0x52, 0x00, 0x08,
  0x00, 0x54, 0x00, 0x00, 0x01, 0x66, 0x00, 0x00, 0x02, 0x7c, 0x00, 0x00, 0x58, 0x00, 0xa1, 0x74
};

/* 35-byte FDT down threshold payload for hardware touch interrupt */
const guint8 goodix581a_fdt_down[] = {
  0x1c, 0x01, 0x87, 0x00, 0x80, 0x00, 0x88, 0x00, 0x85, 0x00,
  0x80, 0xba, 0x80, 0xa7, 0x80, 0xb9, 0x80, 0xa9, 0x80, 0xad,
  0x80, 0x9e, 0x00, 0x00, 0x00, 0x00, 0x87, 0x00, 0x80, 0x00,
  0x88, 0x00, 0x85, 0x00, 0x00
};

/* 35-byte FDT up threshold payload for hardware finger release detection */
const guint8 goodix581a_fdt_up[] = {
  0x0e, 0x01, 0x87, 0x00, 0x80, 0x00, 0x88, 0x00, 0x85, 0x00,
  0x80, 0xaf, 0x80, 0x71, 0x80, 0xb7, 0x80, 0x9a, 0x80, 0xa9,
  0x80, 0x17, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00
};

/* Mode 1 payload for calibration baseline acquisition */
const guint8 goodix581a_get_image_mode1[] = {
  0x01, 0x00, 0x87, 0x00, 0x80, 0x00, 0x88, 0x00, 0x85, 0x00
};

/* Mode 5 payload for dermal touch fingerprint acquisition */
const guint8 goodix581a_get_image_mode5[] = {
  0x05, 0x00, 0x87, 0x00, 0x80, 0x00, 0x88, 0x00, 0x85, 0x00
};

/* Payload used to enter FDT mode during device activation. */
const guint8 goodix581a_payload_36[] = {
  0x0d, 0x01, 0x87, 0x00, 0x80, 0x00, 0x88, 0x00, 0x85, 0x00,
  0x80, 0xba, 0x80, 0xa7, 0x80, 0xb9, 0x80, 0xa9, 0x80, 0xad,
  0x80, 0x9e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00
};

static const guint8 goodix581a_psk_zeros[32] = { 0 };

/* Classic Goodix 5xx key: 16 zero bytes followed by the a0..0a pattern. */
static const guint8 goodix581a_psk_5xx[32] = {
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0xa0, 0xb0, 0xc0, 0xd0, 0xe0, 0xf0, 0x01, 0x02,
  0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a,
};

/* Erased flash, seen on parts that were never provisioned. */
static const guint8 goodix581a_psk_erased[32] = {
  0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
  0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
  0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
  0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
};

const Goodix581aPskCandidate goodix581a_psk_candidates[] = {
  { "all-zero", goodix581a_psk_zeros, sizeof (goodix581a_psk_zeros) },
  { "Goodix 5xx", goodix581a_psk_5xx, sizeof (goodix581a_psk_5xx) },
  { "erased-flash", goodix581a_psk_erased, sizeof (goodix581a_psk_erased) },
};
const guint goodix581a_psk_candidate_count =
  G_N_ELEMENTS (goodix581a_psk_candidates);

static gboolean
goodix581a_bytes_nonzero (const guint8 *data, gsize len)
{
  for (gsize i = 0; i < len; i++)
    {
      if (data[i] == 0)
        return FALSE;
    }

  return TRUE;
}

/* Goodix OTP CRC-8: polynomial 0x07, non-reflected, initial 0x00, inverted
 * final remainder (matches Wbdi.dll 0x1800c50e0 / table at 0x1801fcad0).
 */
guint8
goodix581a_otp_crc8 (const guint8 *data, gsize length)
{
  guint8 crc = 0;

  for (gsize i = 0; i < length; i++)
    {
      crc ^= data[i];
      for (int bit = 0; bit < 8; bit++)
        crc = (crc & 0x80) ? ((guint8) ((crc << 1) ^ 0x07)) : ((guint8) (crc << 1));
    }

  return (guint8) (~crc);
}

/* Validate and decode the 64-byte GM168 OTP following Wbdi.dll
 * (milan_hu_series_update_dac_register_from_otp / _MilanHUSerGetTcodeAndDiffFromOtp
 * / _MilanFSerGetFdtOffsetFromOtp).
 */
void
goodix581a_decode_otp (const guint8        otp[64],
                       Goodix581aOtpCalib *calib)
{
  guint8 ft_info[23];
  guint8 mt_info[23];
  gsize pos = 0;

  memset (calib, 0, sizeof (*calib));

  /* FT_INFO CRC: otp[0x0b..0x15] || otp[0x1c] || otp[0x32..0x3b] || otp[0x3e] -> otp[0x3d] */
  memcpy (ft_info + pos, otp + 0x0b, 11);
  pos += 11;
  ft_info[pos++] = otp[0x1c];
  memcpy (ft_info + pos, otp + 0x32, 10);
  pos += 10;
  ft_info[pos++] = otp[0x3e];
  calib->ft_info_valid =
    goodix581a_bytes_nonzero (otp + 0x32, 4) &&
    goodix581a_otp_crc8 (ft_info, pos) == otp[0x3d];

  calib->ft_dac_valid =
    goodix581a_bytes_nonzero (otp + 0x32, 4) &&
    goodix581a_otp_crc8 (otp + 0x32, 4) == otp[0x3e];

  /* MT_INFO CRC: otp[0x16..0x1b] || otp[0x1d..0x23] || otp[0x28..0x31] -> otp[0x3f] */
  pos = 0;
  memcpy (mt_info + pos, otp + 0x16, 6);
  pos += 6;
  memcpy (mt_info + pos, otp + 0x1d, 7);
  pos += 7;
  memcpy (mt_info + pos, otp + 0x28, 10);
  pos += 10;
  calib->mt_info_valid =
    goodix581a_bytes_nonzero (otp + 0x2e, 4) &&
    goodix581a_otp_crc8 (mt_info, pos) == otp[0x3f];

  calib->mt_dac_valid =
    goodix581a_bytes_nonzero (otp + 0x2e, 4) &&
    goodix581a_otp_crc8 (otp + 0x2e, 4) == otp[0x16];

  if (calib->ft_info_valid || calib->ft_dac_valid)
    {
      calib->dac_source = GOODIX581A_OTP_DAC_FT;
      memcpy (calib->dac, otp + 0x32, 4);
    }
  else if (calib->mt_info_valid || calib->mt_dac_valid)
    {
      calib->dac_source = GOODIX581A_OTP_DAC_MT;
      memcpy (calib->dac, otp + 0x2e, 4);
    }
  else
    {
      guint8 matches = 0;

      for (int i = 0; i < 4; i++)
        {
          if (otp[0x2e + i] != 0 && otp[0x2e + i] == otp[0x32 + i])
            matches++;
        }

      if (matches == 4)
        {
          calib->dac_source = GOODIX581A_OTP_DAC_FALLBACK;
          memcpy (calib->dac, otp + 0x32, 4);
        }
      else if (matches == 3)
        {
          gboolean all_nonzero = TRUE;

          for (int i = 0; i < 4; i++)
            {
              if (otp[0x2e + i] == otp[0x32 + i])
                {
                  calib->dac[i] = otp[0x2e + i];
                }
              else
                {
                  guint sum = (guint) otp[0x2e + ((i + 1) & 3)] +
                              (guint) otp[0x2e + ((i + 2) & 3)] +
                              (guint) otp[0x2e + ((i + 3) & 3)];
                  calib->dac[i] = (guint8) (sum / 3);
                }

              if (calib->dac[i] == 0)
                all_nonzero = FALSE;
            }

          if (all_nonzero)
            calib->dac_source = GOODIX581A_OTP_DAC_FALLBACK;
          else
            memset (calib->dac, 0, sizeof (calib->dac));
        }
    }

  /* Tcode / diff byte at otp[0x2a..0x2d] (covered by MT_INFO when only MT ran). */
  {
    guint8 raw = 0;

    if (otp[0x2a] != 0 && otp[0x2a] == (guint8) (~otp[0x2b]))
      raw = otp[0x2a];
    else if (otp[0x2d] != 0 && otp[0x2d] == (guint8) (~otp[0x2b]))
      raw = otp[0x2d];
    else if (otp[0x2a] != 0 && otp[0x2d] == otp[0x2a])
      raw = otp[0x2a];

    if (raw != 0)
      {
        guint32 tcode = (((guint32) (raw >> 4) & 0x0f) + 1u) << 4;
        guint32 diff = ((((((guint32) (raw & 0x0f) + 2u) * 100u * 0x100u) / tcode) / 3u) >> 4) & 0xffu;

        calib->has_tcode_diff = TRUE;
        calib->tcode = (guint16) tcode;
        calib->diff = (guint16) diff;
      }
  }

  /* 2-of-3 vote for FDT offset in otp[0x1b] (bits[1:0], bits[5:4], ~bits[3:2]). */
  {
    guint8 v = otp[0x1b];
    guint8 a = v & 0x03;
    guint8 b = (v >> 4) & 0x03;
    guint8 c = ((guint8) (~v) >> 2) & 0x03;

    if (a == b || a == c)
      {
        calib->has_fdt_offset = TRUE;
        calib->fdt_offset = a;
      }
    else if (b == c)
      {
        calib->has_fdt_offset = TRUE;
        calib->fdt_offset = b;
      }
  }
}

static void
patch_dac_le16_array (guint8 *buf, gsize buf_len, gsize offset,
                      const guint8 dac[4])
{
  if (!buf || offset + 8 > buf_len)
    return;

  for (gsize i = 0; i < 4; i++)
    {
      buf[offset + i * 2] = dac[i];
      buf[offset + i * 2 + 1] = 0x00;
    }
}

static void
patch_config_reg_mode (guint8 *cfg, gsize cfg_len, guint8 start_off,
                       guint8 len, guint16 target_reg, guint16 val,
                       gboolean preserve_high_byte)
{
  gsize end_off;

  if (!cfg || cfg_len < 256)
    return;

  end_off = (gsize) start_off + (gsize) len;
  if (end_off > cfg_len - 2)
    return;

  for (gsize off = start_off; off + 4 <= end_off; off += 4)
    {
      guint16 reg = (guint16) cfg[off] | ((guint16) cfg[off + 1] << 8);

      if (reg == target_reg)
        {
          guint16 next_val = val;

          if (preserve_high_byte)
            {
              guint16 cur = (guint16) cfg[off + 2] | ((guint16) cfg[off + 3] << 8);
              next_val = (cur & 0xff00u) | (val & 0x00ffu);
            }

          cfg[off + 2] = (guint8) (next_val & 0xffu);
          cfg[off + 3] = (guint8) ((next_val >> 8) & 0xffu);
          return;
        }
    }
}

static void
update_config_checksum (guint8 *cfg, gsize cfg_len)
{
  guint32 sum = 0xa5a5u;
  guint16 csum;

  if (!cfg || cfg_len < 256)
    return;

  for (gsize off = 0; off < 254; off += 2)
    sum += (guint32) cfg[off] | ((guint32) cfg[off + 1] << 8);

  csum = (guint16) (0u - sum);
  cfg[254] = (guint8) (csum & 0xffu);
  cfg[255] = (guint8) ((csum >> 8) & 0xffu);
}

void
goodix581a_apply_otp_to_payloads (const Goodix581aOtpCalib *calib,
                                  guint8                   *mcu_config,
                                  gsize                     mcu_config_len,
                                  guint8                   *fdt_down,
                                  gsize                     fdt_down_len,
                                  guint8                   *fdt_up,
                                  gsize                     fdt_up_len,
                                  guint8                   *get_image_mode1,
                                  gsize                     get_image_mode1_len,
                                  guint8                   *get_image_mode5,
                                  gsize                     get_image_mode5_len,
                                  guint8                   *payload_36,
                                  gsize                     payload_36_len)
{
  g_return_if_fail (calib != NULL);

  if (calib->dac_source != GOODIX581A_OTP_DAC_NONE)
    {
      patch_dac_le16_array (fdt_down, fdt_down_len, 2, calib->dac);
      patch_dac_le16_array (fdt_down, fdt_down_len, 26, calib->dac);
      patch_dac_le16_array (fdt_up, fdt_up_len, 2, calib->dac);
      patch_dac_le16_array (get_image_mode1, get_image_mode1_len, 2, calib->dac);
      patch_dac_le16_array (get_image_mode5, get_image_mode5_len, 2, calib->dac);
      patch_dac_le16_array (payload_36, payload_36_len, 2, calib->dac);
    }

  if (mcu_config && mcu_config_len >= 256)
    {
      if (calib->has_tcode_diff)
        {
          if (calib->tcode > 0)
            patch_config_reg_mode (mcu_config, mcu_config_len,
                                   mcu_config[9], mcu_config[10],
                                   0x005cu, calib->tcode, FALSE);
          if (calib->diff > 0)
            patch_config_reg_mode (mcu_config, mcu_config_len,
                                   mcu_config[5], mcu_config[6],
                                   0x0082u, (guint16) ((calib->diff << 8) | 0x0080u),
                                   FALSE);
        }

      if (calib->has_fdt_offset && calib->fdt_offset > 0)
        patch_config_reg_mode (mcu_config, mcu_config_len,
                               mcu_config[5], mcu_config[6],
                               0x0056u, (guint16) (calib->fdt_offset + 4u),
                               TRUE);

      update_config_checksum (mcu_config, mcu_config_len);
    }
}
