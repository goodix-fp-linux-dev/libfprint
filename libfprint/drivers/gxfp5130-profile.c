/*
 * Goodix GXFP5130 — profile data / decoders. See gxfp5130-profile.h.
 * Decoders ported from upstream gxfpmoc decoder.c / plain.c / fpn.c
 * (Metrohan/gxfp5130-linux); checksums from goodix_proto.c.
 * UNVALIDATED ON HARDWARE.
 */

#include "gxfp5130-profile.h"

#include <errno.h>
#include <string.h>

guint8
gxfp5130_proto_checksum (guint8 cmd, guint16 decl_len, const guint8 *payload, gsize payload_len)
{
  guint32 sum = (guint32) cmd + (decl_len & 0xff) + ((decl_len >> 8) & 0xff);
  for (gsize i = 0; i < payload_len; i++)
    sum += payload[i];
  return (guint8) (GXFP5130_CHECKSUM_SEED - (guint8) sum);
}

gssize
gxfp5130_build_frame (guint8 cmd, const guint8 *payload, gsize payload_len,
                      guint8 *out, gsize out_cap)
{
  guint16 decl_len;
  gsize total;
  if (!out || (payload_len && !payload) || payload_len > 0xff00u)
    return -1;
  decl_len = (guint16) (1u + payload_len);
  total = 1u + 2u + payload_len + 1u;
  if (total > out_cap)
    return -1;
  out[0] = cmd;
  out[1] = (guint8) (decl_len & 0xff);
  out[2] = (guint8) ((decl_len >> 8) & 0xff);
  if (payload_len)
    memcpy (out + 3, payload, payload_len);
  out[3 + payload_len] = gxfp5130_proto_checksum (cmd, decl_len, payload, payload_len);
  return (gssize) total;
}

gboolean
gxfp5130_parse_goodix_body (const guint8 *buf, gsize buf_len, guint8 *cmd_out,
                            guint16 *decl_len_out, const guint8 **payload_out,
                            guint16 *payload_len_out, gboolean *cksum_ok_out)
{
  guint8 cmd;
  guint16 decl_len, payload_len;
  gsize need;
  if (!buf || buf_len < 4)
    return FALSE;
  cmd = buf[0];
  decl_len = (guint16) buf[1] | ((guint16) buf[2] << 8);
  if (decl_len < 1)
    return FALSE;
  payload_len = (guint16) (decl_len - 1u);
  need = 3u + (gsize) payload_len + 1u;
  if (need > buf_len)
    return FALSE;
  if (cmd_out) *cmd_out = cmd;
  if (decl_len_out) *decl_len_out = decl_len;
  if (payload_out) *payload_out = buf + 3;
  if (payload_len_out) *payload_len_out = payload_len;
  if (cksum_ok_out)
    *cksum_ok_out = gxfp5130_proto_checksum (cmd, decl_len, buf + 3, payload_len) == buf[3 + payload_len];
  return TRUE;
}

gboolean
gxfp5130_parse_tap_record (const guint8 *data, gsize len, Gxfp5130TapHdr *hdr_out,
                           const guint8 **payload_out, gsize *payload_len_out)
{
  Gxfp5130TapHdr hdr;
  if (!data || len < sizeof (hdr))
    return FALSE;
  memcpy (&hdr, data, sizeof (hdr));
  if (sizeof (hdr) + (gsize) hdr.len != len)
    return FALSE;
  if (hdr_out) *hdr_out = hdr;
  if (payload_out) *payload_out = data + sizeof (hdr);
  if (payload_len_out) *payload_len_out = hdr.len;
  return TRUE;
}

gssize
gxfp5130_build_tx_packet (guint8 mp_type, const guint8 *payload, gsize payload_len,
                          guint8 *out, gsize out_cap)
{
  Gxfp5130TxPktHdr h;
  if (!out || (payload_len && !payload) || payload_len > GXFP5130_TX_PAYLOAD_MAX)
    return -1;
  if (sizeof (h) + payload_len > out_cap)
    return -1;
  memset (&h, 0, sizeof (h));
  h.mp_flags = GXFP5130_MP_FLAGS_FROM_TYPE (mp_type);
  h.payload_len = (guint16) payload_len;
  memcpy (out, &h, sizeof (h));
  if (payload_len)
    memcpy (out + sizeof (h), payload, payload_len);
  return (gssize) (sizeof (h) + payload_len);
}

/* --- decoders (upstream decoder.c, verbatim logic) --- */

static void
unpack_sample4 (guint8 b0, guint8 b1, guint8 b2, guint8 b3, guint8 b4, guint8 b5,
                guint16 *s0, guint16 *s1, guint16 *s2, guint16 *s3)
{
  *s0 = ((b0 & 0x0F) << 8) | b1;
  *s1 = (b3 << 4) | (b0 >> 4);
  *s2 = ((b5 & 0x0F) << 8) | b2;
  *s3 = (b4 << 4) | (b5 >> 4);
}

static gboolean
decode_milan (const guint8 *payload, gsize payload_len, gint rows, gint cols,
              Gxfp5130DecodedImage *out)
{
  gint stride = ((rows + 2) * 3) / 2;
  gint take_per_block = (rows * 3) / 2 + 1;
  gsize need = (gsize) stride * cols;
  guint8 *pu;
  guint16 *col_major, *row_major;
  gint total, out_i = 0, idx = 0;
  gsize in_i = 0;
  if (!payload || !out || rows <= 0 || cols <= 0 || payload_len < need)
    return FALSE;
  pu = g_malloc ((gsize) take_per_block * cols);
  for (gint c = 0; c < cols; c++)
    memcpy (pu + (gsize) c * take_per_block, payload + (gsize) c * stride, take_per_block);
  total = rows * cols;
  col_major = g_new0 (guint16, total);
  while (in_i < (gsize) take_per_block * cols && out_i < total)
    {
      if (out_i % rows == rows - 2)
        {
          if (in_i + 4 > (gsize) take_per_block * cols) break;
          col_major[out_i] = ((pu[in_i] & 0x0F) << 8) | pu[in_i + 1];
          col_major[out_i + 1] = (pu[in_i + 3] << 4) | (pu[in_i] >> 4);
          out_i += 2; in_i += 4;
        }
      else
        {
          if (in_i + 6 > (gsize) take_per_block * cols) break;
          guint16 s0, s1, s2, s3;
          unpack_sample4 (pu[in_i], pu[in_i + 1], pu[in_i + 2], pu[in_i + 3],
                          pu[in_i + 4], pu[in_i + 5], &s0, &s1, &s2, &s3);
          col_major[out_i] = s0; col_major[out_i + 1] = s1;
          col_major[out_i + 2] = s2; col_major[out_i + 3] = s3;
          out_i += 4; in_i += 6;
        }
    }
  if (out_i != total) { g_free (pu); g_free (col_major); return FALSE; }
  row_major = g_new (guint16, total);
  for (gint r = 0; r < rows; r++)
    for (gint c = 0; c < cols; c++)
      row_major[idx++] = col_major[(gsize) c * rows + r];
  g_free (pu); g_free (col_major);
  out->pixels = row_major; out->rows = rows; out->cols = cols;
  return TRUE;
}

static gboolean
decode_chicago (const guint8 *payload, gsize payload_len, gint rows, gint cols,
                gboolean is_u16le, Gxfp5130DecodedImage *out)
{
  gint total = rows * cols;
  if (!payload || !out || rows <= 0 || cols <= 0)
    return FALSE;
  if (is_u16le)
    {
      guint16 *pixels;
      if (payload_len < (gsize) total * 2)
        return FALSE;
      pixels = g_new (guint16, total);
      for (gint i = 0; i < total; i++)
        pixels[i] = ((guint16) payload[i * 2 + 1] << 8) | payload[i * 2];
      out->pixels = pixels; out->rows = rows; out->cols = cols;
      return TRUE;
    }
  if (payload_len < 6)
    return FALSE;
  {
    guint16 *out_pixels = g_new0 (guint16, total);
    gint out_idx = 0, in_off = 0;
    gboolean transpose = payload_len != 0x960;
    for (; in_off + 6 <= (gint) payload_len; in_off += 6)
      {
        guint16 s[4];
        unpack_sample4 (payload[in_off], payload[in_off + 1], payload[in_off + 2],
                        payload[in_off + 3], payload[in_off + 4], payload[in_off + 5],
                        &s[0], &s[1], &s[2], &s[3]);
        for (gint off = 0; off < 4; off++)
          {
            gint i = out_idx + off;
            if (transpose)
              {
                gint dst = (i % rows) * cols + (i / rows);
                if (dst < total) out_pixels[dst] = s[off];
              }
            else if (i < total)
              out_pixels[i] = s[off];
          }
        out_idx += 4;
      }
    if (out_idx != total) { g_free (out_pixels); return FALSE; }
    out->pixels = out_pixels; out->rows = rows; out->cols = cols;
    return TRUE;
  }
}

gboolean
gxfp5130_decode_auto_detect (const guint8 *buf, gsize len, Gxfp5130DecodeAutoResult *res)
{
  static const struct { Gxfp5130DecodeMode mode; gsize packed_len; } modes[] = {
    { GXFP5130_DECODE_MILANG_RAW, 0x39C0 },
    { GXFP5130_DECODE_MILANG_NAV, 0x0540 },
    { GXFP5130_DECODE_CHICAGOH_RAW, 0x1E00 },
    { GXFP5130_DECODE_CHICAGOH_NAV, 0x0960 },
    { GXFP5130_DECODE_CHICAGOH_RAW_U16LE, 0x2800 },
    { GXFP5130_DECODE_CHICAGOH_NAV_U16LE, 0x0C80 },
  };
  if (!buf || !res)
    return FALSE;
  for (gsize i = 0; i < G_N_ELEMENTS (modes); i++)
    {
      gsize pl = modes[i].packed_len;
      if (len == pl) { res->mode = modes[i].mode; res->payload = buf; res->payload_len = pl; return TRUE; }
      if (len == pl + 4) { res->mode = modes[i].mode; res->payload = buf; res->payload_len = pl; return TRUE; }
      if (len == 5 + pl) { res->mode = modes[i].mode; res->payload = buf + 5; res->payload_len = pl; return TRUE; }
      if (len == 5 + pl + 4) { res->mode = modes[i].mode; res->payload = buf + 5; res->payload_len = pl; return TRUE; }
    }
  return FALSE;
}

gboolean
gxfp5130_decode_image (const guint8 *buf, gsize len, Gxfp5130DecodeMode mode,
                       Gxfp5130DecodedImage *out)
{
  if (!buf || !out)
    return FALSE;
  switch (mode)
    {
    case GXFP5130_DECODE_AUTO: {
      Gxfp5130DecodeAutoResult res;
      if (!gxfp5130_decode_auto_detect (buf, len, &res)) return FALSE;
      return gxfp5130_decode_image (res.payload, res.payload_len, res.mode, out);
    }
    case GXFP5130_DECODE_MILANG_RAW: return decode_milan (buf, len, 0x36, 0xB0, out);
    case GXFP5130_DECODE_MILANG_NAV: return decode_milan (buf, len, 0x36, 0x10, out);
    case GXFP5130_DECODE_CHICAGOH_RAW: return decode_chicago (buf, len, 0x40, 0x50, FALSE, out);
    case GXFP5130_DECODE_CHICAGOH_NAV: return decode_chicago (buf, len, 0x40, 0x19, FALSE, out);
    case GXFP5130_DECODE_CHICAGOH_RAW_U16LE: return decode_chicago (buf, len, 0x40, 0x50, TRUE, out);
    case GXFP5130_DECODE_CHICAGOH_NAV_U16LE: return decode_chicago (buf, len, 0x40, 0x19, TRUE, out);
    }
  return FALSE;
}

void
gxfp5130_decoded_image_free (Gxfp5130DecodedImage *img)
{
  if (!img) return;
  g_free (img->pixels); img->pixels = NULL; img->rows = 0; img->cols = 0;
}

/* --- plain image sink (upstream plain.c) --- */

static guint32
crc32_mpeg2 (const guint8 *buf, gsize len)
{
  static guint32 table[256];
  static gboolean inited = FALSE;
  if (!inited)
    {
      for (guint32 i = 0; i < 256; i++)
        {
          guint32 c = i << 24;
          for (gint bit = 0; bit < 8; bit++)
            c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : (c << 1);
          table[i] = c;
        }
      inited = TRUE;
    }
  guint32 crc = 0xFFFFFFFFu;
  for (gsize i = 0; i < len; i++)
    crc = table[((crc >> 24) ^ buf[i]) & 0xFFu] ^ (crc << 8);
  return crc;
}

static gboolean
image_crc_check (const guint8 *buf, gsize len)
{
  guint32 crc, expected;
  if (!buf || len < 4) return FALSE;
  crc = crc32_mpeg2 (buf, len - 4);
  expected = ((guint32) buf[len - 2] << 24) | ((guint32) buf[len - 1] << 16) |
             ((guint32) buf[len - 4] << 8) | buf[len - 3];
  return crc == expected;
}

void
gxfp5130_plain_sink_reset (Gxfp5130PlainSink *s)
{
  if (!s) return;
  if (s->body && s->body_len) memset (s->body, 0, s->body_len);
  g_clear_pointer (&s->body, g_free);
  memset (s->hdr, 0, sizeof (s->hdr));
  s->body_len = 0; s->have_oneframe = FALSE;
}

void
gxfp5130_plain_scan (const guint8 *buf, gsize len, Gxfp5130PlainSink *sink)
{
  gsize off;
  if (!buf || len < 8 || !sink) return;
  for (off = 0; off + 4 <= len; off++)
    {
      guint8 cmd; guint16 decl_len; const guint8 *pl; guint16 pl_len; gboolean ok;
      gsize total;
      if (!gxfp5130_parse_goodix_body (buf + off, len - off, &cmd, &decl_len, &pl, &pl_len, &ok) || !ok)
        continue;
      total = (gsize) pl_len + 4u;
      if (((cmd >> 4) & 0x0F) == 2 && pl_len >= 5 && pl[0] != 0xAA)
        {
          if (!sink->have_oneframe && pl_len - 5 >= 4 && image_crc_check (pl + 5, pl_len - 5))
            {
              sink->body = g_malloc (pl_len - 5);
              memcpy (sink->body, pl + 5, pl_len - 5);
              sink->body_len = pl_len - 5;
              memcpy (sink->hdr, pl, 5);
              sink->have_oneframe = TRUE;
            }
        }
      if (total > 0 && off + total <= len) off += total - 1u;
    }
}

gboolean
gxfp5130_plain_sink_extract (Gxfp5130PlainSink *sink, guint8 out_hdr[5],
                            guint8 **out_body, gsize *out_body_len)
{
  if (!sink || !out_body || !out_body_len) return FALSE;
  *out_body = NULL; *out_body_len = 0;
  if (out_hdr) memset (out_hdr, 0, 5);
  if (!sink->have_oneframe || !sink->body || sink->body_len == 0) return FALSE;
  *out_body = g_malloc (sink->body_len);
  memcpy (*out_body, sink->body, sink->body_len);
  *out_body_len = sink->body_len;
  if (out_hdr) memcpy (out_hdr, sink->hdr, 5);
  memset (sink->body, 0, sink->body_len);
  g_free (sink->body); sink->body = NULL; sink->body_len = 0; sink->have_oneframe = FALSE;
  return TRUE;
}

gboolean
gxfp5130_fpn_correct (guint16 *pixels, gint rows, gint cols, const Gxfp5130DecodedImage *dark)
{
  gsize total; guint16 gmin = 4095, gmax = 0; gdouble scale;
  if (!pixels || rows <= 0 || cols <= 0) return FALSE;
  total = (gsize) rows * cols;
  if (dark)
    {
      if (dark->rows != rows || dark->cols != cols || !dark->pixels) return FALSE;
      for (gsize i = 0; i < total; i++)
        {
          gint32 v = (gint32) pixels[i] - (gint32) dark->pixels[i];
          pixels[i] = (guint16) (v >= 0 ? v : -v);
        }
    }
  for (gint y = 1; y < rows - 1; y++)
    for (gint x = 1; x < cols - 1; x++)
      {
        guint16 v = pixels[(gsize) y * cols + x];
        if (v < gmin) gmin = v;
        if (v > gmax) gmax = v;
      }
  if (gmax > gmin)
    {
      scale = 4095.0 / (gdouble) (gmax - gmin);
      for (gsize i = 0; i < total; i++)
        {
          gdouble v = ((gdouble) pixels[i] - gmin) * scale;
          pixels[i] = (guint16) (CLAMP (v, 0.0, 4095.0) + 0.5);
        }
    }
  return TRUE;
}
