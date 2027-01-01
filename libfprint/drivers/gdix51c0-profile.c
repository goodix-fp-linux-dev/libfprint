/*
 * Goodix GDIX51C0 — profile data / decoders. See gdix51c0-profile.h.
 *
 * Framing mirrors upstream gdix51c0-proto.c (goodix_wire_encode_* /
 * goodix_wire_decode_*), unpacking mirrors goodix_raw12_decode +
 * ChicagoHUDataRegroup. UNVALIDATED ON HARDWARE.
 */

#include "gdix51c0-profile.h"

#include <string.h>

const GoodixTlsImageGeometry GDIX51C0_GEOMETRY = {
  .packed_group_bytes = 6,
  .pixels_per_group = 4,
  .groups_per_row = 16,        /* 64-sample fast axis / 4 */
  .tail_pixel_count = 0,
  .tail_byte_offsets = { 0xff, 0xff, 0xff, 0xff },
  .row_bytes = 96,             /* 16 groups * 6 bytes */
  .wire_rows = GDIX51C0_SENSOR_HEIGHT, /* 80 slow-axis rows */
  .header_bytes = 0,
  .trailer_bytes = 0,
  .width = GDIX51C0_WIDTH,
  .height = GDIX51C0_HEIGHT,
  .wire_orientation = GOODIX_TLS_GEOM_WIRE_TRANSPOSED,
  .input_kind = GOODIX_TLS_INPUT_U16_FLATFIELD,
  .squash_shift = 0,
  .crop_x = 0,
  .crop_y = 0,
  .stripe_width = GDIX51C0_WIDTH,
  .stripe_height = GDIX51C0_HEIGHT,
  .stripe_transpose = FALSE,
  .stack_step = 0,
};

gboolean
gdix51c0_build_outer_header (guint8 type, guint16 payload_len, guint8 header[4])
{
  if (!header)
    return FALSE;
  header[0] = type;
  header[1] = (guint8) (payload_len & 0xff);
  header[2] = (guint8) ((payload_len >> 8) & 0xff);
  header[3] = (guint8) (header[0] + header[1] + header[2]);
  return TRUE;
}

gboolean
gdix51c0_parse_outer_header (const guint8 header[4], guint8 *type,
                             guint16 *payload_len)
{
  if (!header || (guint8) (header[0] + header[1] + header[2]) != header[3])
    return FALSE;
  if (type)
    *type = header[0];
  if (payload_len)
    *payload_len = (guint16) header[1] | ((guint16) header[2] << 8);
  return TRUE;
}

gssize
gdix51c0_build_command (guint8 cmd, const guint8 *payload, gsize payload_len,
                        guint8 *out, gsize out_cap)
{
  guint16 decl_len;
  gsize total;
  guint sum;
  if (!out || (payload_len && !payload) || payload_len > G_MAXUINT16 - 1)
    return -1;
  decl_len = (guint16) (payload_len + 1);
  total = 3 + payload_len + 1;
  if (total > out_cap)
    return -1;
  out[0] = cmd;
  out[1] = (guint8) (decl_len & 0xff);
  out[2] = (guint8) ((decl_len >> 8) & 0xff);
  if (payload_len)
    memcpy (out + 3, payload, payload_len);
  sum = 0;
  for (gsize i = 0; i < total - 1; i++)
    sum += out[i];
  out[total - 1] = (guint8) (GDIX51C0_CHECKSUM_SEED - (guint8) sum);
  return (gssize) total;
}

gboolean
gdix51c0_decode_command (const guint8 *packet, gsize packet_len,
                         gboolean allow_null_checksum, guint8 *cmd_out,
                         const guint8 **payload_out, gsize *payload_len_out,
                         gboolean *cksum_ok)
{
  guint16 decl_len;
  gsize total;
  guint sum;
  if (!packet || packet_len < 4)
    return FALSE;
  decl_len = (guint16) packet[1] | ((guint16) packet[2] << 8);
  if (decl_len < 1)
    return FALSE;
  total = 3 + (gsize) decl_len;
  if (total > packet_len)
    return FALSE;
  sum = 0;
  for (gsize i = 0; i + 1 < total; i++)
    sum += packet[i];
  if (cksum_ok)
    *cksum_ok = (guint8) (GDIX51C0_CHECKSUM_SEED - (guint8) sum) == packet[total - 1] ||
                (allow_null_checksum && packet[total - 1] == 0x88u);
  if (cksum_ok && !*cksum_ok)
    return FALSE;
  if (cmd_out)
    *cmd_out = packet[0];
  if (payload_out)
    *payload_out = packet + 3;
  if (payload_len_out)
    *payload_len_out = decl_len - 1;
  return TRUE;
}

gboolean
gdix51c0_decode_frame (const guint8 *packed, gsize packed_len, guint16 *out)
{
  g_autoptr(GError) error = NULL;
  if (!packed || !out || packed_len != GDIX51C0_PACKED_LENGTH)
    return FALSE;
  /* Geometry: 80 wire rows x 96 bytes, transposed unpack writes
   * image[x * width + wire_y] where x is the fast-axis position and
   * wire_y the slow-axis row — exactly the Chicago regroup
   * dst = (n % 64) * 80 + n / 64. */
  return goodix_tls_image_unpack_frame (&GDIX51C0_GEOMETRY, packed, packed_len,
                                        out, &error);
}

void
gdix51c0_frame_to_8bit (const guint16 *src, guint border, guint8 *dst)
{
  if (!src || !dst)
    return;
  goodix_tls_image_normalize_u16 (src, GDIX51C0_WIDTH, GDIX51C0_HEIGHT,
                                  border, dst);
}
