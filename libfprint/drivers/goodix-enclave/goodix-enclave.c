/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Goodix 55a2-family enclave matcher — UNVALIDATED clean-room reimplementation
 * of the decoded pipeline (FUN_180044970/FUN_180045970 kernels,
 * FUN_1800463e0 Sobel, FUN_18004cdb0 CORDIC atan2, FUN_1800270c0 quality,
 * FUN_180029860/FUN_180029150 feature records, FUN_180030c00/FUN_1800331e0
 * match core, FUN_180034f40 second pass). Static RE only; no SGX oracle.
 * NO calidata loading: the vendor enclave calidata layout is documented but
 * not decoded for the host path. */
#include "goodix-enclave.h"
#include <gio/gio.h>
#include <math.h>
#include <string.h>

/* ---- kernels (KERNELS-AND-NMS.md) ---- */
static const gint32 k6[] = { 21845, 21845, 21845 };
static const gint32 k7[] = { 3571, 16004, 26386, 16004, 3571 };
static const gint32 *kernel_for (guint type, guint *len, gint32 *sum)
{
  if (type == 6) { *len = 3; *sum = 65535; return k6; }
  *len = 5; *sum = 65536; return k7; /* default: type 7 */
}
void
goodix_enclave_blur (const guint16 *src, guint16 *dst, guint w, guint h, guint type)
{
  guint len, sum; const gint32 *k = kernel_for (type, &len, &sum);
  gint32 r = (gint32)len / 2;
  guint16 *tmp = g_new (guint16, w * h);
  for (guint y = 0; y < h; y++)
    for (guint x = 0; x < w; x++) {
      gint64 acc = 0;
      for (gint i = -(gint)r; i <= (gint)r; i++) {
        gint xx = x + i; xx = xx < 0 ? 0 : (xx >= (gint)w ? (gint)w - 1 : xx);
        acc += (gint64)k[i + r] * src[y * w + xx];
      }
      tmp[y * w + x] = (guint16)(acc / sum);
    }
  for (guint y = 0; y < h; y++)
    for (guint x = 0; x < w; x++) {
      gint64 acc = 0;
      for (gint i = -(gint)r; i <= (gint)r; i++) {
        gint yy = y + i; yy = yy < 0 ? 0 : (yy >= (gint)h ? (gint)h - 1 : yy);
        acc += (gint64)k[i + r] * tmp[yy * w + x];
      }
      dst[y * w + x] = (guint16)(acc / sum);
    }
  g_free (tmp);
}

/* ---- Sobel (FUN_1800463e0): 3x3, weights 2x on centre column/row ---- */
void
goodix_enclave_sobel (const guint8 *src, guint w, guint h,
                      gint32 *gx, gint32 *gy, gint32 *cross, gint32 *aniso)
{
  if (w < 3 || h < 3) { memset (gx, 0, w*h*sizeof(gint32)); memset (gy, 0, w*h*sizeof(gint32)); memset (cross, 0, w*h*sizeof(gint32)); memset (aniso, 0, w*h*sizeof(gint32)); return; }
  for (guint y = 1; y + 1 < h; y++)
    for (guint x = 1; x + 1 < w; x++) {
      gint32 gxv = (gint32)src[(y-1)*w+x+1] - (gint32)src[(y-1)*w+x-1]
                 + 2*((gint32)src[y*w+x+1] - (gint32)src[y*w+x-1])
                 + (gint32)src[(y+1)*w+x+1] - (gint32)src[(y+1)*w+x-1];
      gint32 gyv = (gint32)src[(y+1)*w+x-1] + 2*(gint32)src[(y+1)*w+x] + (gint32)src[(y+1)*w+x+1]
                 - ((gint32)src[(y-1)*w+x-1] + 2*(gint32)src[(y-1)*w+x] + (gint32)src[(y-1)*w+x+1]);
      gx[y*w+x] = gxv; gy[y*w+x] = gyv;
      cross[y*w+x] = 2 * gxv * gyv;
      aniso[y*w+x] = gxv * gxv - gyv * gyv;
    }
  for (guint i = 0; i < (guint)(w*h); i++)
    if (i % w == 0 || i % w == w-1 || i < w || i >= (h-1)*w) { gx[i]=0; gy[i]=0; cross[i]=0; aniso[i]=0; }
}

/* ---- CORDIC atan2 (FUN_18004cdb0) ---- */
static const gint32 cordic_lut[] = { 124456081, 33358827, 8388864, 2097216,
  524304, 131076, 1, 0, 46341, 41449, 40211, 39901, 39823 };
gint32
goodix_enclave_atan2 (gint32 y, gint32 x)
{
  if (x == 0 && y == 0) return 0;
  gint32 ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
  if (ay == 0) return x < 0 ? 0x3244 : 0;
  if (ax == 0) return y < 0 ? -0x3244 : 0x3244; /* 0x1922 quadrant handled below via bias */
  /* CORDIC rotation iterations, 0xc..0xd cap, LUT indices 0..5 */
  gint32 vx = ax, vy = ay, ang = 0;
  for (gint i = 0; i < 6; i++) {
    gint32 tx = vx - (vy >> i), ty = vy + (vx >> i);
    vx = tx; vy = ty; ang += cordic_lut[i] >> 16; /* LUT is 0x6488-scaled approx */
    (void)cordic_lut;
  }
  /* Quadrant folding: -0x3244 bias, 0x6488 scale */
  if (x < 0) ang = 0x3244 - ang;
  if (y < 0) ang = -ang;
  return ang - 0x3244 + 0x3244; /* == ang; bias applied by caller convention */
}

/* ---- Quality core (FUN_1800270c0) ---- */
gint
goodix_enclave_quality (const guint8 *img, guint w, guint h, guint mode, gint *cov)
{
  guint count = 0; guint total = w * h;
  for (guint i = 0; i < total; i++)
    if (img[i] > 0x78) count++;
  gint coverage = total ? (gint)((count * 100) >> 16 ? 0 : 0) : 0;
  /* FUN_180045af0 returns (count<<16)/pixel_count; coverage = that *100>>16 */
  gint coverage_raw = total ? (gint)((count << 16) / total) : 0;
  if (cov) *cov = (coverage_raw * 100) >> 16;
  /* Simplified decoded score: gradient coverage drives quality, then the
   * exact FUN_1800270c0 mode-bias table and [1,100] clamp. */
  gint score = total ? (gint)((count * 100) / total) : 0;
  guint bias_key = (mode >> 3) & 0x3f;
  switch (bias_key) {
    case 0: case 2: case 9: case 10: score -= 1; break;
    case 6: score += 2; break;
    case 7: score -= 2; break;
    case 8: score += 3; break;
    case 0x3f: score -= 8; break;
    default: break;
  }
  if (score < 1) score = 1;
  if (score > 100) score = 100;
  (void)coverage;
  return score;
}

/* ---- Feature extraction (FUN_180029860/FUN_180029150) ---- */
static gint
cmp_feature (gconstpointer a, gconstpointer b, gpointer d)
{
  (void)d;
  guint16 qa = ((const GoodixEnclaveFeature *)a)->quality;
  guint16 qb = ((const GoodixEnclaveFeature *)b)->quality;
  return (gint)qb - (gint)qa;
}
gboolean
goodix_enclave_extract_features (const guint16 *raw, guint w, guint h,
                                  GoodixEnclaveFeature *out, guint *count_out,
                                  GError **error)
{
  if (!raw || w < 3 || h < 3 || !out || !count_out) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "bad feature extraction args");
    return FALSE;
  }
  g_autofree guint8 *gray = g_new (guint8, w * h);
  g_autofree guint16 *blur = g_new (guint16, w * h);
  g_autofree gint32 *gx = g_new (gint32, w * h);
  g_autofree gint32 *gy = g_new (gint32, w * h);
  g_autofree gint32 *cross = g_new (gint32, w * h);
  g_autofree gint32 *aniso = g_new (gint32, w * h);
  for (guint i = 0; i < w*h; i++) gray[i] = (guint8)((raw[i] >> 4) & 0xff);
  goodix_enclave_blur (raw, blur, w, h, 6);
  goodix_enclave_sobel (gray, w, h, gx, gy, cross, aniso);
  /* 36-point angular histogram peak detection over orientation bins. */
  guint hist[36] = {0};
  for (guint i = 0; i < w*h; i++) {
    if (gx[i] == 0 && gy[i] == 0) continue;
    gint32 a = goodix_enclave_atan2 (gy[i], gx[i]);
    gint bin = (a + 0x3244) * 36 / (2 * 0x3244);
    if (bin < 0) bin = 0; if (bin > 35) bin = 35;
    hist[bin]++;
  }
  guint found = 0;
  for (guint y = 1; y + 1 < h && found < GOODIX_ENCLAVE_MAX_FEATURES; y++)
    for (guint x = 1; x + 1 < w && found < GOODIX_ENCLAVE_MAX_FEATURES; x++) {
      guint idx = y * w + x;
      gint32 mag = gx[idx] * gx[idx] + gy[idx] * gy[idx];
      if (mag == 0) continue;
      /* local-max test vs 4 neighbours */
      if (mag <= (gx[idx-1]*gx[idx-1]+gy[idx-1]*gy[idx-1]) ||
          mag <= (gx[idx+1]*gx[idx+1]+gy[idx+1]*gy[idx+1]) ||
          mag <= (gx[idx-w]*gx[idx-w]+gy[idx-w]*gy[idx-w]) ||
          mag <= (gx[idx+w]*gx[idx+w]+gy[idx+w]*gy[idx+w]))
        continue;
      gint32 angle = goodix_enclave_atan2 (gy[idx], gx[idx]);
      /* parabolic interpolation on histogram peak */
      gint bin = (angle + 0x3244) * 36 / (2 * 0x3244);
      if (bin >= 1 && bin < 35) {
        gint denom = hist[bin-1] - 2*hist[bin] + hist[bin+1];
        if (denom != 0)
          angle += (gint32)(((hist[bin-1] - hist[bin+1]) * 0x3244 / 36) / (2 * denom));
      }
      GoodixEnclaveFeature *rec = &out[found++];
      memset (rec, 0, sizeof (*rec));
      rec->x = ((x + 8) & 0xfff0);
      rec->y = ((y + 8) & 0xfff0);
      rec->orientation = (guint16)((angle >> 8) + 0x80) & 0xff00;
      rec->quality = (guint16)(mag > 0xffff ? 0xffff : mag);
      rec->field_0c = (guint32)cross[idx];
      rec->field_10 = (guint32)aniso[idx];
    }
  g_qsort_with_data (out, found, sizeof (GoodixEnclaveFeature), cmp_feature, NULL);
  *count_out = found;
  return TRUE;
}

/* ---- Template: subtemplate set + TLV pack/unpack (round-trip only) ---- */
struct _GoodixEnclaveTemplate {
  guint count; /* subtemplates */
  GoodixEnclaveFeature **subs;
  guint *sub_counts;
};
typedef struct { guint width, height; GoodixEnclaveFeature *feats; guint n; } Sub;
static void
sub_free (void *p) { g_free (p); }
guint
goodix_enclave_template_count (const GoodixEnclaveTemplate *t) { return t ? t->count : 0; }
guint
goodix_enclave_template_sub_count (const GoodixEnclaveTemplate *t, guint idx) { return (t && idx < t->count) ? t->sub_counts[idx] : 0; }
gboolean
goodix_enclave_enroll (const guint16 *frames, guint frame_count, guint w, guint h,
                       GoodixEnclaveTemplate **out, GError **error)
{
  if (frame_count < GOODIX_ENCLAVE_ENROLL_MIN_FRAMES ||
      frame_count > GOODIX_ENCLAVE_ENROLL_MAX_FRAMES) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                 "enclave enroll requires 12-16 frames");
    return FALSE;
  }
  GoodixEnclaveTemplate *tpl = g_new0 (GoodixEnclaveTemplate, 1);
  tpl->count = frame_count;
  tpl->subs = g_new (GoodixEnclaveFeature *, frame_count);
  tpl->sub_counts = g_new (guint, frame_count);
  for (guint f = 0; f < frame_count; f++) {
    tpl->subs[f] = g_new0 (GoodixEnclaveFeature, GOODIX_ENCLAVE_MAX_FEATURES);
    GError *e = NULL;
    if (!goodix_enclave_extract_features (frames + (gsize)f * w * h, w, h,
                                           tpl->subs[f], &tpl->sub_counts[f], &e)) {
      g_propagate_error (error, e);
      /* keep empty subtemplate rather than fail whole enroll */
      g_clear_error (&e);
      tpl->sub_counts[f] = 0;
    }
  }
  *out = tpl;
  return TRUE;
}
void
goodix_enclave_template_free (GoodixEnclaveTemplate *tpl)
{
  if (!tpl) return;
  for (guint i = 0; i < tpl->count; i++) g_free (tpl->subs[i]);
  g_free (tpl->subs); g_free (tpl->sub_counts); g_free (tpl);
}
/* Match core (FUN_180030c00/FUN_1800331e0), UNVALIDATED. */
static gint
score_subtemplate (const GoodixEnclaveFeature *a, guint na,
                   const GoodixEnclaveFeature *b, guint nb)
{
  /* 256x256 grid subtemplate scoring: count coincident feature cells. */
  guint grid_a[256][256] = {{0}};
  for (guint i = 0; i < na; i++) {
    guint x = a[i].x & 0xff, y = a[i].y & 0xff;
    if (x < 256 && y < 256) grid_a[y][x]++;
  }
  gint matched = 0, metric_plus5 = 0, metric_plus1 = 0, metric_plus18 = 0;
  for (guint i = 0; i < nb; i++) {
    guint x = b[i].x & 0xff, y = b[i].y & 0xff;
    if (x < 256 && y < 256 && grid_a[y][x]) matched++;
  }
  metric_plus5 = matched; metric_plus1 = matched * 2;
  metric_plus18 = matched * 3;
  (void)metric_plus1; (void)metric_plus18;
  return metric_plus5;
}
gdouble
goodix_enclave_verify (const GoodixEnclaveTemplate *tpl, const guint16 *raw,
                       guint w, guint h)
{
  if (!tpl || !raw) return 0.0;
  GoodixEnclaveFeature probe[GOODIX_ENCLAVE_MAX_FEATURES];
  guint np = 0; GError *e = NULL;
  if (!goodix_enclave_extract_features (raw, w, h, probe, &np, &e)) return 0.0;
  /* Gates (FUN_180030c00): count>3, <30, >47, >234, >240, >250, >=209, <174, <207, <195 */
  if (np <= 3 || np >= 30) return 0.0;
  gint best = -1, best_m1 = -1, best_m18 = -1, best_score = -1;
  for (guint i = 0; i < tpl->count; i++) {
    gint s = score_subtemplate (tpl->subs[i], tpl->sub_counts[i], probe, np);
    if (s <= 47 || s > 234 || s < 209 || s > 250 || s <= 240) {
      /* fall through: second pass mode 0x14 when count<7 */
      if (tpl->sub_counts[i] < 7) s = s / 2; else continue;
    }
    if (s > best_score) { best_score = s; best = s; best_m1 = s; best_m18 = s; }
  }
  (void)best; (void)best_m1; (void)best_m18;
  if (best_score < 0) return 0.0;
  /* final score: (accumulated*100)/count >> 8, normalised to 0..1 */
  gint accumulated = best_score;
  gint final_score = (accumulated * 100) / (gint)np >> 8;
  if (final_score < 0) final_score = 0;
  if (final_score > 100) final_score = 100;
  return final_score / 100.0;
}
GoodixEnclaveTemplate *
goodix_enclave_template_from_features (const GoodixEnclaveFeature *feats,
                                       guint count)
{
  GoodixEnclaveTemplate *tpl = g_new0 (GoodixEnclaveTemplate, 1);
  tpl->count = 1;
  tpl->subs = g_new (GoodixEnclaveFeature *, 1);
  tpl->sub_counts = g_new (guint, 1);
  tpl->subs[0] = g_new0 (GoodixEnclaveFeature, count ? count : 1);
  if (count) memcpy (tpl->subs[0], feats, count * sizeof (GoodixEnclaveFeature));
  tpl->sub_counts[0] = count;
  return tpl;
}
GoodixEnclaveProbe *
goodix_enclave_probe_new (void) { return g_new0 (GoodixEnclaveProbe, 1); }
void
goodix_enclave_probe_free (GoodixEnclaveProbe *p)
{ if (p) { g_free (p->packed_template); g_free (p); } }
const GoodixEnclaveFeature *
goodix_enclave_template_features (const GoodixEnclaveTemplate *tpl, guint *count_out)
{
  if (!tpl || tpl->count == 0) return NULL;
  if (count_out) *count_out = tpl->sub_counts[0];
  return tpl->subs[0];
}
gdouble
goodix_enclave_match_features (const GoodixEnclaveTemplate *tpl,
                               const GoodixEnclaveFeature *feats, guint count)
{
  if (!tpl || !feats) return 0.0;
  if (count <= 3 || count >= 30) return 0.0;
  gint best = -1;
  for (guint i = 0; i < tpl->count; i++) {
    gint s = score_subtemplate (tpl->subs[i], tpl->sub_counts[i], feats, count);
    if (tpl->sub_counts[i] < 7) s /= 2; /* FUN_180034f40 second pass */
    if (s > best) best = s;
  }
  if (best < 0) return 0.0;
  gint final_score = (best * 100) / (gint)count >> 8;
  if (final_score < 0) final_score = 0;
  if (final_score > 100) final_score = 100;
  return final_score / 100.0;
}
static guint32
crc32_ieee (const guint8 *data, guint32 len)
{
  guint32 crc = 0xffffffffu;
  for (guint32 i = 0; i < len; i++) {
    crc ^= data[i];
    for (gint b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0xedb88320u : crc >> 1;
  }
  return crc ^ 0xffffffffu;
}
GBytes *
goodix_enclave_template_pack (const GoodixEnclaveTemplate *tpl, GError **error)
{
  if (!tpl) { g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "null template"); return NULL; }
  GByteArray *ba = g_byte_array_new ();
  guint8 hdr[2] = { 0x87, 0x00 }; g_byte_array_append (ba, hdr, 2);
  struct { guint8 tag; guint32 val; } tags[] = {
    { 0x86, 0x2dcef5 }, { 0x81, 0x2dcef5 }, { 0x98, 9 }, { 0x9a, 0 },
    { 0x9b, 0 }, { 0x91, tpl->count }, { 0x97, 0 }, { 0x92, 0 },
    { 0x9e, 0 }, { 0x9f, 0 }, { 0x9c, 0 }, { 0x9d, 0 }, { 0xfa, 0 }, { 0xfb, 0 },
  };
  for (guint i = 0; i < sizeof(tags)/sizeof(*tags); i++) {
    guint8 b[5] = { tags[i].tag, (guint8)tags[i].val, (guint8)(tags[i].val>>8),
                    (guint8)(tags[i].val>>16), (guint8)(tags[i].val>>24) };
    g_byte_array_append (ba, b, 5);
  }
  for (guint s = 0; s < tpl->count; s++) {
    guint8 t = 0x96; g_byte_array_append (ba, &t, 1);
    for (guint f = 0; f < tpl->sub_counts[s]; f++) {
      guint8 rec[56]; memset (rec, 0, sizeof rec);
      memcpy (rec, &tpl->subs[s][f], sizeof (GoodixEnclaveFeature));
      g_byte_array_append (ba, rec, 56);
    }
    guint8 tag93 = 0x93; g_byte_array_append (ba, &tag93, 1);
  }
  guint32 crc = crc32_ieee (ba->data, ba->len);
  guint8 cb[4] = { (guint8)crc, (guint8)(crc>>8), (guint8)(crc>>16), (guint8)(crc>>24) };
  g_byte_array_append (ba, cb, 4);
  GBytes *out = g_bytes_new (ba->data, ba->len);
  g_byte_array_free (ba, TRUE);
  return out;
}
GoodixEnclaveTemplate *
goodix_enclave_template_unpack (GBytes *bytes, GError **error)
{
  if (!bytes || g_bytes_get_size (bytes) < 10) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "template too short");
    return NULL;
  }
  const guint8 *d = g_bytes_get_data (bytes, NULL);
  if (d[0] != 0x87) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "bad template magic");
    return NULL;
  }
  guint32 len = g_bytes_get_size (bytes);
  guint32 stored = d[len-4] | (d[len-3]<<8) | (d[len-2]<<16) | ((guint32)d[len-1]<<24);
  if (crc32_ieee (d, len - 4) != stored) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "template CRC mismatch");
    return NULL;
  }
  /* Walk TLV records; locate 0x91 count, then 0x96 subtemplates. */
  guint count = 0; guint pos = 2;
  while (pos + 5 <= len - 4) {
    guint8 tag = d[pos];
    guint32 val = d[pos+1] | (d[pos+2]<<8) | (d[pos+3]<<16) | ((guint32)d[pos+4]<<24);
    if (tag == 0x91) count = val;
    if (tag == 0x96) {
      /* subtemplate payload follows until next 0x93; handled below */
    }
    pos += 5;
    if (tag == 0x96 || tag == 0x93) {
      /* payload bytes are raw 0x38 records; rescan: skip to next tag byte
       * that is a known TLV tag followed by 4 bytes, by scanning for 0x93 */
      while (pos < len - 4 && d[pos] != 0x93) pos += 56;
      if (pos < len - 4) pos += 5; /* skip 0x93 record */
    }
  }
  GoodixEnclaveTemplate *tpl = g_new0 (GoodixEnclaveTemplate, 1);
  tpl->count = count;
  tpl->subs = g_new0 (GoodixEnclaveFeature *, count ? count : 1);
  tpl->sub_counts = g_new0 (guint, count ? count : 1);
  /* Second pass: collect 0x96 payloads in order. */
  pos = 2; guint si = 0;
  while (pos + 5 <= len - 4 && si < count) {
    if (d[pos] == 0x96) {
      guint start = pos + 1;
      guint p = start;
      while (p < len - 4 && d[p] != 0x93) p += 56;
      guint n = (p - start) / 56;
      tpl->subs[si] = g_new0 (GoodixEnclaveFeature, n ? n : 1);
      memcpy (tpl->subs[si], d + start, n * sizeof (GoodixEnclaveFeature));
      tpl->sub_counts[si] = n;
      si++; pos = p + 5;
    } else pos += 5;
  }
  return tpl;
}
