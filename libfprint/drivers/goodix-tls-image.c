/*
 * Goodix host-TLS sensor family - shared image algorithm core.
 *
 * See goodix-tls-image.h. Algorithms moved verbatim from
 * goodix55a2-image.c; only the 55a2 constants became parameters.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "goodix-tls-image.h"

#include "fpi-device.h"

#include <math.h>
#include <string.h>

static gint
compare_u16 (gconstpointer a,
             gconstpointer b)
{
  guint16 lhs = *(const guint16 *) a;
  guint16 rhs = *(const guint16 *) b;

  return (lhs > rhs) - (lhs < rhs);
}

static gint
compare_double (gconstpointer a,
                gconstpointer b)
{
  gdouble lhs = *(const gdouble *) a;
  gdouble rhs = *(const gdouble *) b;

  return (lhs > rhs) - (lhs < rhs);
}

gboolean
goodix_tls_image_build_calibration (const guint16 *frames,
                                    guint          frame_count,
                                    gsize          pixel_count,
                                    guint16       *baseline,
                                    GError       **error)
{
  g_autofree guint16 *samples = NULL;

  if (frame_count == 0 || !(frame_count & 1))
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_DATA_INVALID,
                           "Calibration requires an odd number of frames");
      return FALSE;
    }

  samples = g_new (guint16, frame_count);
  for (guint pixel = 0; pixel < pixel_count; pixel++)
    {
      for (guint frame = 0; frame < frame_count; frame++)
        samples[frame] = frames[frame * pixel_count + pixel];

      qsort (samples, frame_count, sizeof (*samples), compare_u16);
      baseline[pixel] = samples[frame_count / 2];
    }

  return TRUE;
}

gboolean
goodix_tls_image_calibration_stable (const guint16 *frames,
                                     guint          frame_count,
                                     guint          width,
                                     guint          height,
                                     guint          border,
                                     gsize          pixel_count,
                                     const guint16 *baseline,
                                     gdouble        maximum_mean_deviation,
                                     GError       **error)
{
  g_autofree gdouble *frame_deviations = g_new (gdouble, frame_count);

  for (guint frame = 0; frame < frame_count; frame++)
    {
      guint64 deviation = 0;
      guint count = 0;

      for (guint y = border; y + border < height; y++)
        for (guint x = border; x + border < width; x++)
          {
            guint index = y * width + x;
            guint16 value = frames[frame * pixel_count + index];

            deviation += value > baseline[index] ?
                         value - baseline[index] : baseline[index] - value;
            count++;
          }

      frame_deviations[frame] = (gdouble) deviation / count;
    }

  qsort (frame_deviations, frame_count, sizeof (*frame_deviations),
         compare_double);
  if (frame_deviations[frame_count / 2] > maximum_mean_deviation)
    {
      g_set_error (error, FP_DEVICE_ERROR,
                   FP_DEVICE_ERROR_DATA_INVALID,
                   "Calibration frames are not stable "
                   "(median deviation %.1f, max %.1f; limit %.1f)",
                   frame_deviations[frame_count / 2],
                   frame_deviations[frame_count - 1],
                   maximum_mean_deviation);
      return FALSE;
    }

  return TRUE;
}

void
goodix_tls_image_flat_field (const guint16 *raw,
                             const guint16 *baseline,
                             const guint16 *gain_q13,
                             guint16       *corrected,
                             gsize          pixel_count,
                             guint          q13_one)
{
  for (guint i = 0; i < pixel_count; i++)
    {
      guint denominator = gain_q13 && gain_q13[i] ? gain_q13[i] : q13_one;
      guint signal = baseline[i] > raw[i] ? baseline[i] - raw[i] : 0;
      guint64 value = (guint64) signal * q13_one + denominator / 2;

      corrected[i] = MIN (value / denominator, GOODIX_TLS_IMAGE_MAX_VALUE);
    }
}

static gdouble
percentile_from_histogram (const guint *histogram,
                           guint        count,
                           gdouble      percentile)
{
  gdouble rank = (count - 1) * percentile;
  guint lower_rank = floor (rank);
  guint upper_rank = ceil (rank);
  guint seen = 0;
  guint lower = 0;
  guint upper = 0;

  for (guint value = 0; value <= GOODIX_TLS_IMAGE_MAX_VALUE; value++)
    {
      if (seen <= lower_rank && lower_rank < seen + histogram[value])
        lower = value;
      if (seen <= upper_rank && upper_rank < seen + histogram[value])
        {
          upper = value;
          break;
        }
      seen += histogram[value];
    }

  return lower + (rank - lower_rank) * (upper - lower);
}

void
goodix_tls_image_normalize_u16 (const guint16 *src,
                                guint          width,
                                guint          height,
                                guint          border,
                                guint8         *dst)
{
  guint histogram[4096] = { 0 };
  guint nonzero = 0;
  guint interior = 0;
  gdouble low;
  gdouble high;

  for (guint y = border; y + border < height; y++)
    for (guint x = border; x + border < width; x++)
      {
        guint16 value = MIN (src[y * width + x], GOODIX_TLS_IMAGE_MAX_VALUE);

        interior++;
        if (value)
          {
            histogram[value]++;
            nonzero++;
          }
      }

  if (!nonzero)
    {
      memset (histogram, 0, sizeof (histogram));
      histogram[0] = interior;
      nonzero = interior;
    }

  low = percentile_from_histogram (histogram, nonzero, 0.01);
  high = percentile_from_histogram (histogram, nonzero, 0.99);
  if (high <= low)
    {
      memset (dst, 0, width * height);
      return;
    }

  for (guint i = 0; i < width * height; i++)
    {
      gdouble scaled = (src[i] - low) * 255.0 / (high - low);

      dst[i] = CLAMP ((gint) nearbyint (scaled), 0, 255);
    }
}

void
goodix_tls_image_finger_metrics (const guint16 *frame,
                                 guint          width,
                                 guint          height,
                                 guint          border,
                                 guint          active_threshold,
                                 gdouble       *mean,
                                 gdouble       *active_fraction)
{
  guint64 sum = 0;
  guint active = 0;
  guint count = 0;

  for (guint y = border; y + border < height; y++)
    for (guint x = border; x + border < width; x++)
      {
        guint16 value = frame[y * width + x];

        sum += value;
        active += value > active_threshold;
        count++;
      }

  *mean = (gdouble) sum / count;
  *active_fraction = (gdouble) active / count;
}

void
goodix_tls_image_contrast_stretch (guint8 *img,
                                   gsize   n)
{
  guint hist[256] = { 0 };
  guint lo = 0, hi = 255, cum = 0;

  g_return_if_fail (img != NULL);

  /* Per-stripe 5/95 percentile stretch so NBIS gets strong ridge contrast. */
  for (guint i = 0; i < n; i++)
    hist[img[i]]++;
  for (guint v = 0; v < 256; v++)
    {
      cum += hist[v];
      if (lo == 0 && cum >= n * 5 / 100)
        lo = v;
      if (cum >= n * 95 / 100)
        {
          hi = v;
          break;
        }
    }
  if (hi <= lo)
    hi = lo + 1;

  for (guint i = 0; i < n; i++)
    {
      gint v = ((gint) img[i] - (gint) lo) * 255 /
               ((gint) hi - (gint) lo);
      img[i] = (guint8) CLAMP (v, 0, 255);
    }
}

guint
goodix_tls_image_mean_abs_diff (const guint8 *a,
                                const guint8 *b,
                                gsize         n)
{
  guint64 sum = 0;

  g_return_val_if_fail (a != NULL && b != NULL, 0);

  for (guint i = 0; i < n; i++)
    sum += a[i] > b[i] ? a[i] - b[i] : b[i] - a[i];

  return (guint) (sum / n);
}
