/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include "goodix-touch.h"

#define GT_MAX_BINARY_BYTES 16u /* 128-bit binary descriptor */
#define GT_PATCH_LEN        16u /* 4x4 normalized patch */

typedef struct {
  guint32 x;            /* Q8 subpixel coord */
  guint32 y;            /* Q8 subpixel coord */
  gint16  orientation;  /* Q12 ridge orientation in [-pi/2, pi/2] */
  guint16 quality;
  guint8  has_fine;
  guint8  has_coarse;
  guint8  has_binary;
  guint8  reserved;
  gint8   fine[GT_PATCH_LEN];
  gint8   coarse[GT_PATCH_LEN];
  guint8  binary[GT_MAX_BINARY_BYTES];
} GoodixTouchFeature;

/* Compact packed dense verification planes at metric_step resolution. */
typedef struct {
  guint   mw;
  guint   mh;
  guint   step;
  guint   nbytes;
  guint   valid_count;
  guint8 *ridge_bits;     /* 1 = high-pass ridge (>0), 0 = valley */
  guint8 *secondary_bits; /* 1 = local intensity > masked 80th pct */
  guint8 *valid_bits;     /* 1 = inside foreground mask & non-flat */
} GoodixTouchMetricMap;

struct _GoodixTouchProbe {
  guint32              profile_id;
  guint                width;
  guint                height;
  gint                 quality;
  gint                 coverage;
  guint                count;
  GoodixTouchFeature   feats[GOODIX_TOUCH_MAX_FEATURES];
  GoodixTouchMetricMap map;
};

typedef struct {
  guint16 a;
  guint16 b;
  guint16 inliers;
  guint16 reserved;
  gdouble overlap_ratio;
  gdouble score;
  gdouble transform[6];
} GoodixTouchRelation;

struct _GoodixTouchTemplate {
  GoodixTouchProfile profile;
  GoodixTouchOptions opts;
  GPtrArray         *subs;      /* GoodixTouchProbe* */
  GArray            *relations; /* GoodixTouchRelation */
};

/* Prep helpers (goodix-touch-prep.c) */
void goodix_touch_blur_u16 (const guint16 *src, guint16 *dst,
                            guint w, guint h, guint type);
void goodix_touch_sobel_u8 (const guint8 *src, guint w, guint h,
                            gint32 *gx, gint32 *gy,
                            gint32 *cross, gint32 *aniso);
void goodix_touch_prepare_frame (const GoodixTouchProfile *profile,
                                 GoodixTouchPrepMode       prep_mode,
                                 const guint16            *raw_u16,
                                 guint8                   *gray_out,
                                 guint8                   *mask_out,
                                 gfloat                   *hp_out,
                                 gint                     *quality_out,
                                 gint                     *coverage_out);

/* Bit helpers */
static inline guint
gt_get_bit (const guint8 *plane, guint idx)
{
  return (plane[idx >> 3] >> (idx & 7u)) & 1u;
}

static inline void
gt_set_bit (guint8 *plane, guint idx)
{
  plane[idx >> 3] |= (guint8)(1u << (idx & 7u));
}

/* Metric map helpers */
void goodix_touch_metric_map_init (GoodixTouchMetricMap *map,
                                   guint w, guint h, guint step);
void goodix_touch_metric_map_clear (GoodixTouchMetricMap *map);
GoodixTouchMetricMap goodix_touch_metric_map_copy (const GoodixTouchMetricMap *src);
GoodixTouchProbe *goodix_touch_probe_copy (const GoodixTouchProbe *src);

/* CRC-32 IEEE (matches goodix-enclave / Windows) */
guint32 goodix_touch_crc32 (const guint8 *data, gsize len);
