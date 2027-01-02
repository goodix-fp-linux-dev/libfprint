/*
 * Goodix 27c6:5125 (APP12509) — static profile data.
 * See goodix5125-profile.h.
 *
 * UNVALIDATED ON HARDWARE. The CONFIG90 type-12 template below is
 * verbatim from upstream goodix_config90.c (Rockytkg GPL-2.0-or-later
 * adaptation noted there); the 224-byte buffer is patched from the
 * device OTP by goodix5125_derive_config90() in goodix5125.c.
 */

#include "goodix5125-profile.h"

/* Wire raster (goodix_image_decoder.c): 5120 sequential 12-bit
 * pixels (1280 groups of 4), preceded by 8 bytes and followed by a
 * 4-byte CRC-32/MPEG-2 trailer. The decoder maps wire index w to
 * raster[(w % 64) * 80 + w / 64]. The core unpacker's
 * WIRE_TRANSPOSED case writes image[x * width + wire_y] for
 * wire_y = w / 64 and x = w % 64, i.e. exactly that mapping, so
 * the geometry uses 80 wire rows of 64 pixels (16 groups, 96
 * bytes) rather than the 64x80 row view. */
const GoodixTlsImageGeometry GOODIX5125_GEOMETRY = {
  .packed_group_bytes = 6,
  .pixels_per_group = 4,
  .groups_per_row = 16,
  .tail_pixel_count = 0,
  .tail_byte_offsets = { 0xff, 0xff, 0xff, 0xff },
  .row_bytes = 96,
  .wire_rows = GOODIX5125_WIDTH,
  .header_bytes = 8,
  .trailer_bytes = 4,
  .width = GOODIX5125_WIDTH,
  .height = GOODIX5125_HEIGHT,
  .wire_orientation = GOODIX_TLS_GEOM_WIRE_TRANSPOSED,
  .input_kind = GOODIX_TLS_INPUT_U16_FLATFIELD,
  .squash_shift = 0,
  .crop_x = 0,
  .crop_y = 0,
  .stripe_width = GOODIX5125_WIDTH,
  .stripe_height = GOODIX5125_HEIGHT,
  .stripe_transpose = FALSE,
  .stack_step = 0,
};

const guint8 goodix5125_config90_template[GOODIX5125_CONFIG90_LENGTH] = {
  0x70, 0x11, 0x74, 0x85, 0x00, 0x85, 0x2c, 0xb1, 0x18, 0xc9, 0x14, 0xdd, 0x00, 0xdd, 0x00, 0xdd,
  0x00, 0xba, 0x00, 0x01, 0x80, 0xca, 0x00, 0x04, 0x00, 0x84, 0x00, 0x15, 0xb3, 0x86, 0x00, 0x00,
  0xc4, 0x88, 0x00, 0x00, 0xba, 0x8a, 0x00, 0x00, 0xb2, 0x8c, 0x00, 0x00, 0xaa, 0x8e, 0x00, 0x00,
  0xc1, 0x90, 0x00, 0xbb, 0xbb, 0x92, 0x00, 0xb1, 0xb1, 0x94, 0x00, 0x00, 0xa8, 0x96, 0x00, 0x00,
  0xb6, 0x98, 0x00, 0x00, 0x00, 0x9a, 0x00, 0x00, 0x00, 0xd2, 0x00, 0x00, 0x00, 0xd4, 0x00, 0x00,
  0x00, 0xd6, 0x00, 0x00, 0x00, 0xd8, 0x00, 0x00, 0x00, 0x50, 0x00, 0x01, 0x05, 0xd0, 0x00, 0x00,
  0x00, 0x70, 0x00, 0x00, 0x00, 0x72, 0x00, 0x78, 0x56, 0x74, 0x00, 0x34, 0x12, 0x20, 0x00, 0x10,
  0x40, 0x5c, 0x00, 0x80, 0x01, 0x20, 0x02, 0x08, 0x08, 0x36, 0x02, 0x80, 0x00, 0x38, 0x02, 0x80,
  0x00, 0x3a, 0x02, 0x80, 0x00, 0x2a, 0x01, 0x82, 0x03, 0x22, 0x00, 0x01, 0x20, 0x24, 0x00, 0x14,
  0x00, 0x80, 0x00, 0x01, 0x00, 0x5c, 0x00, 0x00, 0x01, 0x56, 0x00, 0x04, 0x20, 0x58, 0x00, 0x03,
  0x02, 0x32, 0x00, 0x0c, 0x02, 0x66, 0x00, 0x03, 0x00, 0x7c, 0x00, 0x00, 0x58, 0x82, 0x00, 0x80,
  0x15, 0x2a, 0x01, 0x08, 0x00, 0x54, 0x00, 0x10, 0x01, 0x62, 0x00, 0x04, 0x03, 0x64, 0x00, 0x19,
  0x00, 0x66, 0x00, 0x03, 0x00, 0x7c, 0x00, 0x00, 0x58, 0x2a, 0x01, 0x08, 0x00, 0x52, 0x00, 0x08,
  0x00, 0x54, 0x00, 0x00, 0x01, 0x66, 0x00, 0x03, 0x00, 0x7c, 0x00, 0x00, 0x58, 0x00, 0x00, 0x00,
};

/* ---- CONFIG90 derivation (driver-local port of upstream
 * goodix_config90.c, GPL-2.0-or-later Rockytkg adaptation) ---- */
static guint8
otp_crc8 (const guint8 *data,
          gsize         length)
{
  guint8 crc = 0;

  for (gsize i = 0; i < length; i++)
    {
      crc ^= data[i];
      for (guint bit = 0; bit < 8; bit++)
        {
          guint shifted = (guint) crc << 1;

          crc = (guint8) ((crc & 0x80u) != 0u ?
                            shifted ^ 0x07u : shifted);
        }
    }
  return (guint8) ~crc;
}

static gboolean
validate_group_crcs (const guint8 otp[GOODIX5125_OTP_LENGTH])
{
  guint8 buffer[27] = { 0 };

  memcpy (buffer, otp, 11);
  memcpy (buffer + 11, otp + 36, 4);
  if (otp_crc8 (buffer, 15) != otp[60])
    return FALSE;

  memcpy (buffer, otp + 11, 9);
  buffer[9] = otp[28];
  memcpy (buffer + 10, otp + 50, 4);
  memcpy (buffer + 14, otp + 56, 4);
  buffer[18] = otp[62];
  if (otp_crc8 (buffer, 19) != otp[61])
    return FALSE;

  memcpy (buffer, otp + 20, 8);
  memcpy (buffer + 8, otp + 29, 7);
  memcpy (buffer + 15, otp + 40, 10);
  memcpy (buffer + 25, otp + 54, 2);
  return otp_crc8 (buffer, 27) == otp[63];
}

static guint16
read_le16 (const guint8 *data)
{
  return (guint16) data[0] | ((guint16) data[1] << 8);
}

static gboolean
patch_unique (guint8  config[GOODIX5125_CONFIG90_LENGTH],
              guint   section,
              guint16 reg,
              guint16 value,
              guint   byte_mode)
{
  guint offset;
  guint count;
  guint match = G_MAXUINT;

  if (section > 7u)
    return FALSE;
  offset = config[2u * section + 1u];
  count = config[2u * section + 2u];
  if (count == 0u || count % 4u != 0u ||
      offset > GOODIX5125_CONFIG90_LENGTH ||
      count > GOODIX5125_CONFIG90_LENGTH - offset)
    return FALSE;
  for (guint i = 0; i < count; i += 4u)
    if (read_le16 (config + offset + i) == reg)
      {
        if (match != G_MAXUINT)
          return FALSE;
        match = offset + i + 2u;
      }
  if (match == G_MAXUINT)
    return FALSE;

  if (byte_mode == 0u || byte_mode == 1u)
    config[match] = (guint8) value;
  if (byte_mode == 0u || byte_mode == 2u)
    config[match + 1u] = (guint8) (value >> 8);
  return TRUE;
}

static void
fix_finalizer (guint8 config[GOODIX5125_CONFIG90_LENGTH])
{
  guint16 sum = 0xa5a5u;

  for (guint i = 0; i < 111u; i++)
    sum = (guint16) (sum + read_le16 (config + 2u * i));
  sum = (guint16) (0u - sum);
  config[222] = (guint8) sum;
  config[223] = (guint8) (sum >> 8);
}

static gboolean
decode_fdt_offset (guint8  encoded,
                   guint8 *offset)
{
  guint8 low;
  guint8 high;
  guint8 inverted;

  if (encoded == 0u)
    {
      *offset = 0u;
      return TRUE;
    }
  low = encoded & 3u;
  high = (encoded >> 4) & 3u;
  inverted = ((guint8) ~encoded >> 2) & 3u;
  if (low == high || low == inverted)
    *offset = low;
  else if (high == inverted)
    *offset = high;
  else
    return FALSE;
  return TRUE;
}


gboolean
goodix5125_derive_config90 (guint16   chip_id,
                            const guint8 *otp,
                            gsize      otp_length,
                            guint8     output[GOODIX5125_CONFIG90_LENGTH])
{
  struct { guint16 dac_registers[4]; guint16 tcode; guint8 delta; guint8 fdt_offset; } result = { 0 };
  guint8 candidate[GOODIX5125_CONFIG90_LENGTH] = { 0 };
  guint8 dac[4] = { 0 };
  guint8 tcode_diff = 0;

  if (output != NULL)
    memset (output, 0, GOODIX5125_CONFIG90_LENGTH);
  if (otp == NULL || output == NULL)
    {
            return FALSE;
    }
  if (chip_id != 0x2503u && chip_id != 0x2504u)
    {
            return FALSE;
    }
  if (otp_length != GOODIX5125_OTP_LENGTH ||
      !validate_group_crcs (otp))
    {
            return FALSE;
    }
  if (otp[50] == 0u || otp[51] == 0u || otp[52] == 0u || otp[53] == 0u ||
      otp_crc8 (otp + 50, 4) != otp[62])
    {
            return FALSE;
    }
  memcpy (dac, otp + 50, sizeof dac);

  if (otp[42] != 0u && otp[42] == (guint8) ~otp[43])
    tcode_diff = otp[42];
  else if (otp[45] != 0u && otp[45] == (guint8) ~otp[43])
    tcode_diff = otp[45];
  else if (otp[42] != 0u && otp[45] == otp[42])
    tcode_diff = otp[42];
  else
    {
            return FALSE;
    }
  if (!decode_fdt_offset (otp[27], &result.fdt_offset))
    {
            return FALSE;
    }

  result.dac_registers[0] = (guint16) (16u * dac[0] | 8u);
  result.dac_registers[1] = dac[1];
  result.dac_registers[2] = dac[2];
  result.dac_registers[3] = dac[3];
  result.tcode = (guint16) (16u * (((tcode_diff >> 4) & 0x0fu) + 1u) + 64u);
  result.delta = (guint8) (((100u * ((tcode_diff & 0x0fu) + 2u) << 8) /
                            result.tcode / 3u) >> 4);

  memcpy (candidate, goodix5125_config90_template, sizeof candidate);
  if (!patch_unique (candidate, 0u, 0x0220u, result.dac_registers[0], 0u) ||
      !patch_unique (candidate, 0u, 0x0236u, result.dac_registers[1], 0u) ||
      !patch_unique (candidate, 0u, 0x0238u, result.dac_registers[2], 0u) ||
      !patch_unique (candidate, 0u, 0x023au, result.dac_registers[3], 0u) ||
      !patch_unique (candidate, 0u, 0x005cu, result.tcode, 0u) ||
      !patch_unique (candidate, 2u, 0x0082u,
                     (guint16) ((guint16) result.delta << 8), 2u) ||
      (result.fdt_offset != 0u &&
       !patch_unique (candidate, 2u, 0x0056u,
                      (guint16) result.fdt_offset + 4u, 1u)))
    {
            return FALSE;
    }
  fix_finalizer (candidate);
  memcpy (output, candidate, sizeof candidate);
  return TRUE;
}

