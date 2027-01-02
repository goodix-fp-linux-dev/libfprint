/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "goodix-touch-internal.h"
#include <math.h>
#include <string.h>

static const gint32 k6[] = { 21845, 21845, 21845 };
static const gint32 k7[] = { 3571, 16004, 26386, 16004, 3571 };

static const gint16 cordic_lut[13] = {
  3217, 1899, 1003, 509, 256, 128, 64, 32, 16, 8, 4, 2, 1
};

gint32
goodix_touch_atan2_q12 (gint32 y, gint32 x)
{
  gint64 ax = x < 0 ? -(gint64)x : (gint64)x;
  gint64 ay = y < 0 ? -(gint64)y : (gint64)y;

  if (ay == 0)
    return x > 0 ? 0 : GOODIX_TOUCH_PI_Q12;
  if (ax == 0)
    return y < 0 ? -GOODIX_TOUCH_HALF_PI_Q12 : GOODIX_TOUCH_HALF_PI_Q12;

  gint64 vx = ax;
  gint64 vy = ay;
  gint32 ang = 0;

  for (gint i = 0; i < 13; i++) {
    gint64 dx = vy >> i;
    gint64 dy = vx >> i;
    if (vy > 0) {
      vx += dx;
      vy -= dy;
      ang += cordic_lut[i];
    } else {
      vx -= dx;
      vy += dy;
      ang -= cordic_lut[i];
    }
    if (vy == 0)
      break;
  }

  if (x < 0)
    ang = GOODIX_TOUCH_PI_Q12 - ang;
  if (y < 0)
    ang = -ang;
  return ang;
}

void
goodix_touch_blur_u16 (const guint16 *src, guint16 *dst,
                       guint w, guint h, guint type)
{
  const gint32 *k = (type == 6) ? k6 : k7;
  gint len = (type == 6) ? 3 : 5;
  gint32 sum = (type == 6) ? 65535 : 65536;
  gint r = len / 2;
  g_autofree guint16 *tmp = g_new (guint16, (gsize)w * h);

  for (guint y = 0; y < h; y++)
    for (guint x = 0; x < w; x++) {
      gint64 acc = 0;
      for (gint i = -r; i <= r; i++) {
        gint xx = CLAMP ((gint)x + i, 0, (gint)w - 1);
        acc += (gint64)k[i + r] * src[(gsize)y * w + xx];
      }
      tmp[(gsize)y * w + x] = (guint16)(acc / sum);
    }

  for (guint y = 0; y < h; y++)
    for (guint x = 0; x < w; x++) {
      gint64 acc = 0;
      for (gint i = -r; i <= r; i++) {
        gint yy = CLAMP ((gint)y + i, 0, (gint)h - 1);
        acc += (gint64)k[i + r] * tmp[(gsize)yy * w + x];
      }
      dst[(gsize)y * w + x] = (guint16)(acc / sum);
    }
}

void
goodix_touch_sobel_u8 (const guint8 *src, guint w, guint h,
                       gint32 *gx, gint32 *gy,
                       gint32 *cross, gint32 *aniso)
{
  gsize total = (gsize)w * h;

  if (w < 3 || h < 3) {
    memset (gx, 0, total * sizeof (gint32));
    memset (gy, 0, total * sizeof (gint32));
    memset (cross, 0, total * sizeof (gint32));
    memset (aniso, 0, total * sizeof (gint32));
    return;
  }

  for (guint y = 0; y < h; y++) {
    for (guint x = 0; x < w; x++) {
      gsize idx = (gsize)y * w + x;
      if (y == 0 || y + 1 == h || x == 0 || x + 1 == w) {
        gx[idx] = 0;
        gy[idx] = 0;
        cross[idx] = 0;
        aniso[idx] = 0;
        continue;
      }
      gint32 gxv = (gint32)src[(gsize)(y - 1) * w + x + 1] - (gint32)src[(gsize)(y - 1) * w + x - 1]
                 + 2 * ((gint32)src[idx + 1] - (gint32)src[idx - 1])
                 + (gint32)src[(gsize)(y + 1) * w + x + 1] - (gint32)src[(gsize)(y + 1) * w + x - 1];
      gint32 gyv = (gint32)src[(gsize)(y + 1) * w + x - 1] + 2 * (gint32)src[(gsize)(y + 1) * w + x]
                 + (gint32)src[(gsize)(y + 1) * w + x + 1]
                 - ((gint32)src[(gsize)(y - 1) * w + x - 1] + 2 * (gint32)src[(gsize)(y - 1) * w + x]
                 + (gint32)src[(gsize)(y - 1) * w + x + 1]);
      gx[idx] = gxv;
      gy[idx] = gyv;
      cross[idx] = 2 * gxv * gyv;
      aniso[idx] = gxv * gxv - gyv * gyv;
    }
  }
}

/* Chicago-inspired masked 11x11 local-mean centering + 3x3 [1 2 1;2 4 2;1 2 1]/16 smooth. */
static void
local_mean_center_u16 (const guint16 *src, const guint8 *mask,
                       guint w, guint h, guint16 *dst)
{
  const gint r = 5;
  g_autofree guint16 *centered = g_new (guint16, (gsize)w * h);

  for (guint y = 0; y < h; y++) {
    gint y0 = MAX (0, (gint)y - r);
    gint y1 = MIN ((gint)h - 1, (gint)y + r);
    for (guint x = 0; x < w; x++) {
      gsize idx = (gsize)y * w + x;
      if (!mask[idx]) {
        centered[idx] = 2048;
        continue;
      }
      gint x0 = MAX (0, (gint)x - r);
      gint x1 = MIN ((gint)w - 1, (gint)x + r);
      gint64 sum = 0;
      gint cnt = 0;
      for (gint yy = y0; yy <= y1; yy++) {
        gsize row = (gsize)yy * w;
        for (gint xx = x0; xx <= x1; xx++) {
          if (mask[row + xx]) {
            sum += src[row + xx];
            cnt++;
          }
        }
      }
      gint32 mean = cnt ? (gint32)((sum + cnt / 2) / cnt) : 2048;
      gint32 val = 2048 + (gint32)src[idx] - mean;
      centered[idx] = (guint16)CLAMP (val, 0, 4095);
    }
  }

  for (guint y = 0; y < h; y++) {
    for (guint x = 0; x < w; x++) {
      gsize idx = (gsize)y * w + x;
      if (y == 0 || y + 1 == h || x == 0 || x + 1 == w) {
        dst[idx] = centered[idx];
        continue;
      }
      gint32 acc =
        centered[(gsize)(y - 1) * w + x - 1] + 2 * centered[(gsize)(y - 1) * w + x] + centered[(gsize)(y - 1) * w + x + 1] +
        2 * centered[idx - 1] + 4 * centered[idx] + 2 * centered[idx + 1] +
        centered[(gsize)(y + 1) * w + x - 1] + 2 * centered[(gsize)(y + 1) * w + x] + centered[(gsize)(y + 1) * w + x + 1];
      dst[idx] = (guint16)((acc + 8) >> 4);
    }
  }
}

void
goodix_touch_prepare_frame (const GoodixTouchProfile *profile,
                            GoodixTouchPrepMode       prep_mode,
                            const guint16            *raw_u16,
                            guint8                   *gray_out,
                            guint8                   *mask_out,
                            gfloat                   *hp_out,
                            gint                     *quality_out,
                            gint                     *coverage_out)
{
  guint w = profile->width;
  guint h = profile->height;
  gsize total = (gsize)w * h;
  g_autofree guint16 *work = g_new (guint16, total);

  /* Initial valid pixel mask: reject saturated rails (0 and 4095). */
  for (gsize i = 0; i < total; i++) {
    guint16 v = raw_u16[i] & 0x0fffu;
    mask_out[i] = (v > 8u && v < 4088u) ? 1u : 0u;
  }

  if (prep_mode == GOODIX_TOUCH_PREP_LOCAL_CENTER) {
    g_autofree guint16 *clamped = g_new (guint16, total);
    for (gsize i = 0; i < total; i++)
      clamped[i] = raw_u16[i] & 0x0fffu;
    local_mean_center_u16 (clamped, mask_out, w, h, work);
    /* Stretch centered [~1024..3072] cleanly into 8-bit using 1%/99% quantiles. */
    guint hist[256] = { 0 };
    guint n_fg = 0;
    for (gsize i = 0; i < total; i++) {
      if (mask_out[i]) {
        hist[(work[i] >> 4) & 0xff]++;
        n_fg++;
      }
    }
    guint lo = 0, hi = 255;
    if (n_fg > 32) {
      guint acc = 0;
      guint t_lo = n_fg / 50u;
      guint t_hi = (n_fg * 49u) / 50u;
      for (guint b = 0; b < 256; b++) {
        acc += hist[b];
        if (acc >= t_lo) { lo = b; break; }
      }
      acc = 0;
      for (guint b = 0; b < 256; b++) {
        acc += hist[b];
        if (acc >= t_hi) { hi = b; break; }
      }
    }
    if (hi <= lo + 4) { lo = 0; hi = 255; }
    gdouble scale = 255.0 / (gdouble)(hi - lo);
    for (gsize i = 0; i < total; i++) {
      gdouble v = ((gdouble)((work[i] >> 4) & 0xff) - (gdouble)lo) * scale;
      gray_out[i] = (guint8)CLAMP (lrint (v), 0, 255);
    }
  } else {
    goodix_touch_blur_u16 (raw_u16, work, w, h, 6);
    for (gsize i = 0; i < total; i++)
      gray_out[i] = (guint8)((work[i] >> 4) & 0xff);
  }

  /* High-pass plane (7x7 box mean subtraction, stride 2 for speed) for dense bits. */
  guint8 min_v = 255, max_v = 0;
  guint64 active = 0;
  for (guint y = 0; y < h; y++) {
    gint y0 = MAX (0, (gint)y - 3);
    gint y1 = MIN ((gint)h - 1, (gint)y + 3);
    for (guint x = 0; x < w; x++) {
      gsize idx = (gsize)y * w + x;
      guint8 gv = gray_out[idx];
      if (gv < min_v) min_v = gv;
      if (gv > max_v) max_v = gv;
      if (mask_out[idx] && gv > 16)
        active++;

      gint x0 = MAX (0, (gint)x - 3);
      gint x1 = MIN ((gint)w - 1, (gint)x + 3);
      gfloat sum = 0.0f;
      gint cnt = 0;
      for (gint yy = y0; yy <= y1; yy += 2) {
        gsize row = (gsize)yy * w;
        for (gint xx = x0; xx <= x1; xx += 2) {
          if (mask_out[row + xx]) {
            sum += (gfloat)gray_out[row + xx];
            cnt++;
          }
        }
      }
      hp_out[idx] = cnt ? ((gfloat)gv - sum / (gfloat)cnt) : 0.0f;
    }
  }

  /* Refine foreground mask: also clear pixels too close to saturated/zero border
   * so dense verification doesn't score artificial frame edges. */
  if (prep_mode == GOODIX_TOUCH_PREP_ENCLAVE_BLUR) {
    for (gsize i = 0; i < total; i++) {
      if (gray_out[i] < 12)
        mask_out[i] = 0;
    }
  }

  gboolean flat = (total == 0) || ((gint)max_v - (gint)min_v < 8);
  gint cov = (!flat && total) ? (gint)((active * 100) / total) : 0;
  if (coverage_out)
    *coverage_out = cov;
  if (quality_out)
    *quality_out = flat ? 1 : CLAMP (cov, 1, 100);
}
