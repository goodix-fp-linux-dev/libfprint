/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Shared one-line integration helpers for Goodix TLS drivers using
 * the unified goodix-touch matcher (FPI_PRINT_GOODIX_TOUCH). */
#pragma once

#include "goodix-touch.h"
#include "fpi-image.h"

#define GOODIX_TOUCH_DRIVER_MIN_FEATURES 8u

static inline gboolean
goodix_touch_attach_probe_u16 (FpImage                  *image,
                               const GoodixTouchProfile *profile,
                               const guint16            *raw_u16,
                               guint                    *nfeats_out,
                               GError                  **error)
{
  GoodixTouchOptions opts = goodix_touch_default_options ();
  g_autoptr(GoodixTouchProbe) probe = NULL;
  g_autoptr(GBytes) packed = NULL;
  guint nfeats;

  probe = goodix_touch_extract_probe (profile, &opts, raw_u16, error);
  nfeats = goodix_touch_probe_feature_count (probe);
  if (nfeats_out)
    *nfeats_out = nfeats;
  if (!probe || nfeats < GOODIX_TOUCH_DRIVER_MIN_FEATURES)
    return FALSE;

  packed = goodix_touch_probe_pack (profile, &opts, probe, error);
  if (!packed)
    return FALSE;
  fp_image_set_touch_probe (image, packed);
  return TRUE;
}

static inline gboolean
goodix_touch_attach_probe_u8 (FpImage                  *image,
                              const GoodixTouchProfile *profile,
                              const guint8             *gray_u8,
                              guint                    *nfeats_out,
                              GError                  **error)
{
  GoodixTouchOptions opts = goodix_touch_default_options ();
  g_autoptr(GoodixTouchProbe) probe = NULL;
  g_autoptr(GBytes) packed = NULL;
  guint nfeats;

  probe = goodix_touch_extract_probe_u8 (profile, &opts, gray_u8, error);
  nfeats = goodix_touch_probe_feature_count (probe);
  if (nfeats_out)
    *nfeats_out = nfeats;
  if (!probe || nfeats < GOODIX_TOUCH_DRIVER_MIN_FEATURES)
    return FALSE;

  packed = goodix_touch_probe_pack (profile, &opts, probe, error);
  if (!packed)
    return FALSE;
  fp_image_set_touch_probe (image, packed);
  return TRUE;
}

/* Downsample an integer-upscaled 2x image (e.g. goodix5e0a 128x160 -> 64x80)
 * and attach its native-resolution goodix-touch probe. */
static inline gboolean
goodix_touch_attach_probe_u8_half (FpImage                  *image,
                                   const GoodixTouchProfile *profile,
                                   const guint8             *gray_2x,
                                   guint                    *nfeats_out,
                                   GError                  **error)
{
  guint w = profile->width;
  guint h = profile->height;
  g_autofree guint8 *native = g_malloc ((gsize) w * h);

  for (guint y = 0; y < h; y++)
    for (guint x = 0; x < w; x++)
      {
        guint sx = x * 2;
        guint sy = y * 2;
        guint stride = w * 2;
        guint sum = (guint) gray_2x[(gsize) sy * stride + sx] +
                    (guint) gray_2x[(gsize) sy * stride + sx + 1] +
                    (guint) gray_2x[(gsize) (sy + 1) * stride + sx] +
                    (guint) gray_2x[(gsize) (sy + 1) * stride + sx + 1];
        native[(gsize) y * w + x] = (guint8) ((sum + 2u) >> 2);
      }

  return goodix_touch_attach_probe_u8 (image, profile, native, nfeats_out, error);
}
