/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "goodix-touch-internal.h"
#include <gio/gio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  guint  x;
  guint  y;
  gint32 angle;
  guint  score;
} TouchCand;

static gint
cmp_cand (gconstpointer a, gconstpointer b, gpointer d)
{
  (void)d;
  const TouchCand *ca = a;
  const TouchCand *cb = b;
  if (cb->score != ca->score)
    return cb->score > ca->score ? 1 : -1;
  if (ca->y != cb->y)
    return ca->y < cb->y ? -1 : 1;
  return ca->x < cb->x ? -1 : (ca->x > cb->x ? 1 : 0);
}

static int
cmp_feat_desc (const void *a, const void *b)
{
  guint16 qa = ((const GoodixTouchFeature *)a)->quality;
  guint16 qb = ((const GoodixTouchFeature *)b)->quality;
  return (int)qb - (int)qa;
}

static gdouble
sample_bilinear (const guint8 *gray, guint w, guint h, gdouble fx, gdouble fy)
{
  if (fx < 0.0) fx = 0.0;
  if (fy < 0.0) fy = 0.0;
  if (fx > (gdouble)(w - 1)) fx = (gdouble)(w - 1);
  if (fy > (gdouble)(h - 1)) fy = (gdouble)(h - 1);

  guint x0 = (guint)fx;
  guint y0 = (guint)fy;
  guint x1 = x0 + 1 < w ? x0 + 1 : x0;
  guint y1 = y0 + 1 < h ? y0 + 1 : y0;
  gdouble tx = fx - x0;
  gdouble ty = fy - y0;

  gdouble v00 = gray[(gsize)y0 * w + x0];
  gdouble v10 = gray[(gsize)y0 * w + x1];
  gdouble v01 = gray[(gsize)y1 * w + x0];
  gdouble v11 = gray[(gsize)y1 * w + x1];
  return (v00 + (v10 - v00) * tx) * (1.0 - ty) +
         (v01 + (v11 - v01) * tx) * ty;
}

static gboolean
build_patch_4x4 (const guint8 *gray, guint w, guint h,
                 guint cx, guint cy, gdouble c, gdouble s,
                 gdouble step, gint8 out[GT_PATCH_LEN])
{
  gdouble vals[GT_PATCH_LEN];
  gdouble mean = 0.0;
  guint k = 0;

  for (gint gy = 0; gy < 4; gy++) {
    gdouble ly = (gy - 1.5) * step;
    for (gint gx = 0; gx < 4; gx++) {
      gdouble lx = (gx - 1.5) * step;
      vals[k] = sample_bilinear (gray, w, h,
                                 (gdouble)cx + c * lx - s * ly,
                                 (gdouble)cy + s * lx + c * ly);
      mean += vals[k];
      k++;
    }
  }
  mean /= (gdouble)GT_PATCH_LEN;

  gdouble var = 0.0;
  for (guint i = 0; i < GT_PATCH_LEN; i++) {
    gdouble d = vals[i] - mean;
    var += d * d;
  }
  gdouble std = sqrt (var / (gdouble)GT_PATCH_LEN);
  if (std < 1e-3) {
    memset (out, 0, GT_PATCH_LEN);
    return FALSE;
  }

  for (guint i = 0; i < GT_PATCH_LEN; i++) {
    gdouble q = ((vals[i] - mean) / std) * 48.0;
    out[i] = (gint8)CLAMP (llround (q), -127, 127);
  }
  return TRUE;
}

/* 64 symmetric rotated offset pairs -> 128 bits where bit (127 - i) is the exact
 * 180-degree rotated pair of bit i, making binary Hamming pi-invariant! */
typedef struct { gint8 x1, y1, x2, y2; } BinPair;

static const BinPair bin_pairs[64] = {
  /* Ring 1 (r~3-4): 16 pairs */
  {-3,-2,  2,-3}, {-2,-3,  3,-1}, { 0,-3,  3, 1}, { 2,-3,  2, 3},
  { 3,-2, -1, 3}, { 3, 0, -2, 3}, { 3, 2, -3, 1}, { 1, 3, -3,-1},
  {-4,-1,  1,-4}, {-2,-4,  4,-2}, { 0,-4,  4, 0}, { 2,-4,  4, 2},
  { 4,-2,  0, 4}, { 4, 0, -2, 4}, { 4, 2, -4, 0}, { 2, 4, -4,-2},
  /* Ring 2 (r~5-7): 16 pairs */
  {-5,-3,  3,-5}, {-3,-5,  5,-3}, { 0,-5,  5, 0}, { 3,-5,  5, 3},
  { 5,-2, -2, 5}, { 5, 1, -4, 5}, { 4, 4, -5, 2}, { 1, 5, -5,-1},
  {-6,-2,  0,-6}, {-4,-5,  4,-5}, { 0,-6,  6,-2}, { 3,-6,  6, 2},
  { 6,-3,  1, 6}, { 6, 0, -3, 6}, { 5, 4, -6, 1}, { 2, 6, -6,-2},
  /* Ring 3 (r~8-10): 16 pairs */
  {-8,-3,  2,-7}, {-5,-6,  6,-5}, { 0,-7,  8,-2}, { 4,-6,  8, 2},
  { 8,-3,  0, 7}, { 8, 1, -5, 6}, { 6, 5, -8, 1}, { 2, 7, -8,-2},
  {-9,-2, -2,-6}, {-6,-5,  3,-7}, {-1,-7,  7,-4}, { 5,-5,  9, 0},
  { 9,-2,  3, 6}, { 8, 3, -4, 7}, { 5, 6, -9, 2}, { 0, 7, -9,-1},
  /* Radial center vs surround: 16 pairs */
  { 0, 0, -4,-2}, { 0, 0, -2,-4}, { 0, 0,  2,-4}, { 0, 0,  4,-2},
  { 0, 0,  4, 2}, { 0, 0,  2, 4}, { 0, 0, -2, 4}, { 0, 0, -4, 2},
  {-2, 0, -7,-2}, { 0,-2,  0,-7}, { 2, 0,  7,-2}, { 0, 2,  0, 7},
  {-3,-3, -8,-5}, { 3,-3,  8,-5}, { 3, 3,  8, 5}, {-3, 3, -8, 5},
};

static gboolean
build_binary_pair (const guint8 *gray, guint w, guint h,
                   guint cx, guint cy, gdouble c, gdouble s,
                   guint8 out[GT_MAX_BINARY_BYTES])
{
  memset (out, 0, GT_MAX_BINARY_BYTES);
  guint set_bits = 0;

  for (guint i = 0; i < 64; i++) {
    gdouble x1 = bin_pairs[i].x1, y1 = bin_pairs[i].y1;
    gdouble x2 = bin_pairs[i].x2, y2 = bin_pairs[i].y2;

    /* Forward orientation (theta): bit i */
    gdouble a1 = sample_bilinear (gray, w, h, cx + c * x1 - s * y1, cy + s * x1 + c * y1);
    gdouble a2 = sample_bilinear (gray, w, h, cx + c * x2 - s * y2, cy + s * x2 + c * y2);
    if (a1 > a2) {
      gt_set_bit (out, i);
      set_bits++;
    }

    /* Exact 180-degree rotated pair (theta + pi): bit (127 - i) */
    gdouble b1 = sample_bilinear (gray, w, h, cx - c * x1 + s * y1, cy - s * x1 - c * y1);
    gdouble b2 = sample_bilinear (gray, w, h, cx - c * x2 + s * y2, cy - s * x2 - c * y2);
    if (b1 > b2) {
      gt_set_bit (out, 127u - i);
      set_bits++;
    }
  }
  return (set_bits > 0 && set_bits < 128);
}

void
goodix_touch_metric_map_init (GoodixTouchMetricMap *map,
                              guint w, guint h, guint step)
{
  if (step < 1) step = 1;
  map->step = step;
  map->mw = (w + step - 1) / step;
  map->mh = (h + step - 1) / step;
  guint bits = map->mw * map->mh;
  map->nbytes = (bits + 7u) >> 3;
  map->valid_count = 0;
  map->ridge_bits = g_malloc0 (map->nbytes);
  map->secondary_bits = g_malloc0 (map->nbytes);
  map->valid_bits = g_malloc0 (map->nbytes);
}

void
goodix_touch_metric_map_clear (GoodixTouchMetricMap *map)
{
  if (!map) return;
  g_clear_pointer (&map->ridge_bits, g_free);
  g_clear_pointer (&map->secondary_bits, g_free);
  g_clear_pointer (&map->valid_bits, g_free);
  memset (map, 0, sizeof (*map));
}

GoodixTouchMetricMap
goodix_touch_metric_map_copy (const GoodixTouchMetricMap *src)
{
  GoodixTouchMetricMap dst = *src;
  if (src->nbytes > 0) {
    dst.ridge_bits = g_malloc (src->nbytes);
    dst.secondary_bits = g_malloc (src->nbytes);
    dst.valid_bits = g_malloc (src->nbytes);
    memcpy (dst.ridge_bits, src->ridge_bits, src->nbytes);
    memcpy (dst.secondary_bits, src->secondary_bits, src->nbytes);
    memcpy (dst.valid_bits, src->valid_bits, src->nbytes);
  }
  return dst;
}

GoodixTouchProbe *
goodix_touch_probe_copy (const GoodixTouchProbe *src)
{
  if (!src) return NULL;
  GoodixTouchProbe *dst = g_new0 (GoodixTouchProbe, 1);
  *dst = *src;
  dst->map = goodix_touch_metric_map_copy (&src->map);
  return dst;
}

static void
build_metric_map (const GoodixTouchProfile *profile,
                  const guint8             *gray,
                  const guint8             *mask,
                  const gfloat             *hp,
                  GoodixTouchMetricMap     *map)
{
  guint w = profile->width;
  guint h = profile->height;
  guint step = profile->metric_step ? profile->metric_step : 2;
  goodix_touch_metric_map_init (map, w, h, step);

  /* Compute 80th percentile of masked intensity (Chicago secondary plane analog). */
  guint hist[256] = { 0 };
  guint fg = 0;
  for (guint my = 0; my < map->mh; my++) {
    guint y = my * step;
    for (guint mx = 0; mx < map->mw; mx++) {
      guint x = mx * step;
      gsize idx = (gsize)y * w + x;
      if (mask[idx]) {
        hist[gray[idx]]++;
        fg++;
      }
    }
  }
  guint sec_thr = 200;
  if (fg > 16) {
    guint target = (fg * 205u + 128u) >> 8;
    guint acc = 0;
    for (guint b = 0; b < 256; b++) {
      acc += hist[b];
      if (acc >= target) {
        sec_thr = b;
        break;
      }
    }
  }

  guint valid = 0;
  for (guint my = 0; my < map->mh; my++) {
    guint y = my * step;
    for (guint mx = 0; mx < map->mw; mx++) {
      guint x = mx * step;
      gsize idx = (gsize)y * w + x;
      guint bit = my * map->mw + mx;
      if (mask[idx] && x >= 1 && x + 1 < w && y >= 1 && y + 1 < h) {
        gt_set_bit (map->valid_bits, bit);
        valid++;
        if (hp[idx] > 0.0f)
          gt_set_bit (map->ridge_bits, bit);
        if (gray[idx] > sec_thr)
          gt_set_bit (map->secondary_bits, bit);
      }
    }
  }
  map->valid_count = valid;
}

GoodixTouchProbe *
goodix_touch_extract_probe (const GoodixTouchProfile *profile,
                            const GoodixTouchOptions *opts,
                            const guint16            *raw_u16,
                            GError                  **error)
{
  if (!profile || !raw_u16 ||
      profile->width < 8 || profile->height < 8 ||
      profile->width > 1024 || profile->height > 1024) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                 "invalid goodix-touch profile or frame");
    return NULL;
  }

  GoodixTouchOptions default_opts = goodix_touch_default_options ();
  if (!opts) opts = &default_opts;

  guint w = profile->width;
  guint h = profile->height;
  gsize total = (gsize)w * h;

  g_autofree guint8 *gray = g_new (guint8, total);
  g_autofree guint8 *mask = g_new (guint8, total);
  g_autofree gfloat *hp = g_new (gfloat, total);
  g_autofree gint32 *gx = g_new (gint32, total);
  g_autofree gint32 *gy = g_new (gint32, total);
  g_autofree gint32 *cross = g_new (gint32, total);
  g_autofree gint32 *aniso = g_new (gint32, total);
  g_autofree gint64 *mag = g_new (gint64, total);

  GoodixTouchProbe *probe = g_new0 (GoodixTouchProbe, 1);
  probe->profile_id = profile->profile_id;
  probe->width = w;
  probe->height = h;

  goodix_touch_prepare_frame (profile, opts->prep_mode, raw_u16,
                              gray, mask, hp,
                              &probe->quality, &probe->coverage);

  build_metric_map (profile, gray, mask, hp, &probe->map);
  goodix_touch_sobel_u8 (gray, w, h, gx, gy, cross, aniso);

  gint64 max_mag = 0;
  for (gsize i = 0; i < total; i++) {
    gint64 m = (gint64)gx[i] * gx[i] + (gint64)gy[i] * gy[i];
    mag[i] = m;
    if (mask[i] && m > max_mag)
      max_mag = m;
  }

  if (max_mag == 0)
    return probe;

  gint64 mag_floor = MAX (16, max_mag / 64);
  guint margin = profile->border_margin ? profile->border_margin : 3;
  guint max_feats = CLAMP (profile->max_features, 16u, GOODIX_TOUCH_MAX_FEATURES);
  gboolean filter_zero_bg = (w >= 120 && h >= 24);

  GArray *cands = g_array_new (FALSE, FALSE, sizeof (TouchCand));
  for (guint y = margin; y + margin < h; y++) {
    for (guint x = margin; x + margin < w; x++) {
      gsize idx = (gsize)y * w + x;
      if (!mask[idx])
        continue;
      gint64 m = mag[idx];
      if (m < mag_floor)
        continue;

      if (filter_zero_bg && opts->prep_mode == GOODIX_TOUCH_PREP_ENCLAVE_BLUR) {
        gboolean near_bg = FALSE;
        for (gint dy = -3; dy <= 3 && !near_bg; dy++)
          for (gint dx = -3; dx <= 3; dx++)
            if (gray[(gsize)((gint)y + dy) * w + ((gint)x + dx)] < 4) {
              near_bg = TRUE;
              break;
            }
        if (near_bg)
          continue;
      }

      if (m < mag[idx - 1] || m <= mag[idx + 1] ||
          m < mag[idx - w] || m <= mag[idx + w] ||
          m < mag[idx - w - 1] || m < mag[idx - w + 1] ||
          m <= mag[idx + w - 1] || m <= mag[idx + w + 1])
        continue;

      gint64 sum_c = 0, sum_a = 0;
      for (gint dy = -1; dy <= 1; dy++)
        for (gint dx = -1; dx <= 1; dx++) {
          gsize ni = (gsize)((gint)y + dy) * w + ((gint)x + dx);
          sum_c += cross[ni];
          sum_a += aniso[ni];
        }
      gint32 t_ang = goodix_touch_atan2_q12 (
        (gint32)CLAMP (sum_c >> 4, G_MININT32 / 2, G_MAXINT32 / 2),
        (gint32)CLAMP (sum_a >> 4, G_MININT32 / 2, G_MAXINT32 / 2));

      TouchCand cand = {
        .x = x,
        .y = y,
        .angle = t_ang / 2,
        .score = (guint)MIN (m, (gint64)G_MAXUINT32),
      };
      g_array_append_val (cands, cand);
    }
  }

  g_array_sort_with_data (cands, cmp_cand, NULL);

  gint nms_r = (gint)(profile->nms_radius ? profile->nms_radius : 5);
  guint found = 0;
  for (guint pass = 0; pass < 2 && found < max_feats; pass++) {
    gint r2 = (pass == 0) ? (nms_r * nms_r) : 4;
    for (guint i = 0; i < cands->len && found < max_feats; i++) {
      const TouchCand *cand = &g_array_index (cands, TouchCand, i);
      gboolean too_close = FALSE;
      for (guint k = 0; k < found; k++) {
        gint dx = (gint)(probe->feats[k].x >> 8) - (gint)cand->x;
        gint dy = (gint)(probe->feats[k].y >> 8) - (gint)cand->y;
        if (dx * dx + dy * dy < r2) {
          too_close = TRUE;
          break;
        }
      }
      if (too_close)
        continue;

      GoodixTouchFeature *rec = &probe->feats[found++];
      rec->x = (((cand->x << 8) + 8u) & 0xfffffff0u);
      rec->y = (((cand->y << 8) + 8u) & 0xfffffff0u);
      rec->orientation = (gint16)cand->angle;
      rec->quality = (guint16)MIN ((guint)sqrt ((gdouble)cand->score), 0xffffu);

      gdouble rad = (gdouble)cand->angle / 4096.0;
      gdouble c = cos (rad);
      gdouble s = sin (rad);

      if (opts->desc_mode == GOODIX_TOUCH_DESC_PATCH_4X4 ||
          opts->desc_mode == GOODIX_TOUCH_DESC_HYBRID) {
        rec->has_fine = build_patch_4x4 (gray, w, h, cand->x, cand->y, c, s, 2.0, rec->fine);
        if (opts->desc_mode == GOODIX_TOUCH_DESC_PATCH_4X4)
          rec->has_coarse = build_patch_4x4 (gray, w, h, cand->x, cand->y, c, s, 5.0, rec->coarse);
      }
      if (opts->desc_mode == GOODIX_TOUCH_DESC_BINARY_PAIR ||
          opts->desc_mode == GOODIX_TOUCH_DESC_HYBRID) {
        rec->has_binary = build_binary_pair (gray, w, h, cand->x, cand->y, c, s, rec->binary);
      }
    }
    if (found >= 16)
      break;
  }

  g_array_free (cands, TRUE);
  qsort (probe->feats, found, sizeof (GoodixTouchFeature), cmp_feat_desc);
  probe->count = found;
  return probe;
}

GoodixTouchProbe *
goodix_touch_extract_probe_u8 (const GoodixTouchProfile *profile,
                               const GoodixTouchOptions *opts,
                               const guint8             *gray_u8,
                               GError                  **error)
{
  if (!profile || !gray_u8 ||
      profile->width < 8 || profile->height < 8 ||
      profile->width > 1024 || profile->height > 1024) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                 "invalid gray frame args");
    return NULL;
  }
  gsize total = (gsize)profile->width * profile->height;
  g_autofree guint16 *raw = g_new (guint16, total);
  for (gsize i = 0; i < total; i++)
    raw[i] = (guint16)gray_u8[i] << 4;
  return goodix_touch_extract_probe (profile, opts, raw, error);
}

guint
goodix_touch_probe_feature_count (const GoodixTouchProbe *probe)
{
  return probe ? probe->count : 0;
}

gint
goodix_touch_probe_quality (const GoodixTouchProbe *probe)
{
  return probe ? probe->quality : 0;
}

gint
goodix_touch_probe_coverage (const GoodixTouchProbe *probe)
{
  return probe ? probe->coverage : 0;
}

void
goodix_touch_probe_free (GoodixTouchProbe *probe)
{
  if (!probe) return;
  goodix_touch_metric_map_clear (&probe->map);
  g_free (probe);
}
