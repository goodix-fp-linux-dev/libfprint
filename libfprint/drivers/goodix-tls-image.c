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

#include "fpi-assembling.h"
#include "fpi-byte-utils.h"
#include "fpi-device.h"

#include <glib/gstdio.h>
#include <math.h>
#include <string.h>

#define GOODIX_TLS_CAL_CACHE_DEFAULT_MAGIC "GXTLSCL1"
#define GOODIX_TLS_CAL_CACHE_VERSION 1u
#define GOODIX_TLS_CAL_CACHE_HDR_LEN (8u + 5u * 4u)
#define GOODIX_TLS_CAL_CACHE_HASH_LEN 32u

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
  g_autofree gdouble *frame_deviations = NULL;

  if (frame_count == 0)
    return FALSE;

  frame_deviations = g_new (gdouble, frame_count);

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

      frame_deviations[frame] = count ? (gdouble) deviation / count : 0.0;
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

void
goodix_tls_image_flat_field_fit (const guint16 *frame,
                                  const guint16 *reference,
                                  gsize          count,
                                  guint8        *out)
{
  double mean_frame = 0, mean_reference = 0;
  double variance = 0, covariance = 0;
  double a, b;
  double min = G_MAXDOUBLE, max = -G_MAXDOUBLE;
  g_autofree double *residual = NULL;

  if (count == 0)
    return;

  residual = g_new (double, count);

  for (gsize i = 0; i < count; i++)
    {
      mean_frame += frame[i];
      mean_reference += reference[i];
    }
  mean_frame /= count;
  mean_reference /= count;

  for (gsize i = 0; i < count; i++)
    {
      double d = (double) reference[i] - mean_reference;

      variance += d * d;
      covariance += ((double) frame[i] - mean_frame) * d;
    }
  /* Degenerate reference (zero variance): no slope is identifiable, so
   * the residual is frame - mean(frame). */
  if (variance == 0)
    {
      a = 0;
      b = mean_frame;
    }
  else
    {
      a = covariance / variance;
      b = mean_frame - a * mean_reference;
    }

  for (gsize i = 0; i < count; i++)
    {
      residual[i] = (double) frame[i] - (a * (double) reference[i] + b);
      if (residual[i] < min)
        min = residual[i];
      if (residual[i] > max)
        max = residual[i];
    }

  for (gsize i = 0; i < count; i++)
    {
      if (max <= min)
        out[i] = 0;
      else
        out[i] = (guint8) (((residual[i] - min) * 0xff) / (max - min));
    }
}

static gdouble
percentile_from_histogram (const guint *histogram,
                           guint        count,
                           gdouble      percentile)
{
  gdouble rank;
  guint lower_rank;
  guint upper_rank;
  guint seen = 0;
  guint lower = 0;
  guint upper = 0;

  if (count == 0)
    return 0.0;

  rank = (count - 1) * percentile;
  lower_rank = floor (rank);
  upper_rank = ceil (rank);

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

  *mean = count ? (gdouble) sum / count : 0.0;
  *active_fraction = count ? (gdouble) active / count : 0.0;
}

void
goodix_tls_image_percentile_stretch (guint8 *img,
                                     gsize   n,
                                     gdouble lo_percentile,
                                     gdouble hi_percentile)
{
  guint hist[256] = { 0 };
  guint lo = 0, hi = 255, cum = 0;
  gboolean have_lo = FALSE;

  g_return_if_fail (img != NULL);

  if (n == 0)
    return;

  for (guint i = 0; i < n; i++)
    hist[img[i]]++;
  for (guint v = 0; v < 256; v++)
    {
      cum += hist[v];
      if (!have_lo && cum >= (guint) (n * lo_percentile / 100.0))
        {
          lo = v;
          have_lo = TRUE;
        }
      if (cum >= (guint) (n * hi_percentile / 100.0))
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

void
goodix_tls_image_contrast_stretch (guint8 *img,
                                   gsize   n)
{
  goodix_tls_image_percentile_stretch (img, n, 5.0, 95.0);
}

const GoodixTlsImageGeometry GOODIX_TLS_IMAGE_GEOMETRY_55A2 = {
  .packed_group_bytes = 6,
  .pixels_per_group = 4,
  .groups_per_row = 13,
  .tail_pixel_count = 2,
  .tail_byte_offsets = { 78, 79, 0xff, 81 },
  .row_bytes = 84,
  .wire_rows = 176,
  .header_bytes = 0,
  .trailer_bytes = 4,
  .width = 176,
  .height = 54,
  .wire_orientation = GOODIX_TLS_GEOM_WIRE_TRANSPOSED,
  .input_kind = GOODIX_TLS_INPUT_U16_FLATFIELD,
  .squash_shift = 0,
  .crop_x = 4,
  .crop_y = 3,
  .stripe_width = 168,
  .stripe_height = 48,
  .stripe_transpose = FALSE,
  .stack_step = 48,
};

void
goodix_tls_image_unpack_group (const guint8 *packed,
                               guint16      pixels[4])
{
  pixels[0] = ((packed[0] & 0x0f) << 8) | packed[1];
  pixels[1] = (packed[3] << 4) | (packed[0] >> 4);
  pixels[2] = ((packed[5] & 0x0f) << 8) | packed[2];
  pixels[3] = (packed[4] << 4) | (packed[5] >> 4);
}

gboolean
goodix_tls_image_unpack_frame (const GoodixTlsImageGeometry *geom,
                               const guint8 *packed,
                               gsize         packed_len,
                               guint16      *image,
                               GError      **error)
{
  gsize expected = (gsize) geom->header_bytes +
                   (gsize) geom->row_bytes * geom->wire_rows;

  if (packed_len != expected)
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                   "Invalid packed frame length %" G_GSIZE_FORMAT, packed_len);
      return FALSE;
    }

  for (guint wire_y = 0; wire_y < geom->wire_rows; wire_y++)
    {
      const guint8 *row = packed + geom->header_bytes +
                          wire_y * geom->row_bytes;
      guint pos = 0;

      for (guint g = 0; g < geom->groups_per_row; g++)
        {
          guint16 pixels[4];
          goodix_tls_image_unpack_group (row + g * geom->packed_group_bytes,
                                         pixels);
          for (guint i = 0; i < geom->pixels_per_group; i++)
            {
              guint x = pos + i;
              if (geom->wire_orientation == GOODIX_TLS_GEOM_WIRE_TRANSPOSED)
                image[x * geom->width + wire_y] = pixels[i];
              else
                image[wire_y * geom->width + x] = pixels[i];
            }
          pos += geom->pixels_per_group;
        }
      /* Tail: pixel 0 from tail_byte_offsets[0]/[1] (high/low nibbles as in
       * a group), pixel 1 from tail_byte_offsets[3] and [0]>>4. Byte 80
       * (0xff slot) is never read. */
      if (geom->tail_pixel_count >= 1)
        {
          guint o0 = geom->tail_byte_offsets[0];
          guint o1 = geom->tail_byte_offsets[1];
          guint16 v = ((row[o0] & 0x0f) << 8) | row[o1];
          if (geom->wire_orientation == GOODIX_TLS_GEOM_WIRE_TRANSPOSED)
            image[pos * geom->width + wire_y] = v;
          else
            image[wire_y * geom->width + pos] = v;
          pos++;
        }
      if (geom->tail_pixel_count >= 2)
        {
          guint o0 = geom->tail_byte_offsets[0];
          guint o3 = geom->tail_byte_offsets[3];
          guint16 v = (row[o3] << 4) | (row[o0] >> 4);
          if (geom->wire_orientation == GOODIX_TLS_GEOM_WIRE_TRANSPOSED)
            image[pos * geom->width + wire_y] = v;
          else
            image[wire_y * geom->width + pos] = v;
          pos++;
        }
    }
  return TRUE;
}

void
goodix_tls_image_crop_stripe_u16 (const GoodixTlsImageGeometry *geom,
                                  const guint16 *src,
                                  guint8        *stripe)
{
  /* The crop rect in source coordinates is stripe_height wide x
   * stripe_width tall when transposed (55x4: 48 wide x 168 tall) and
   * stripe_width wide x stripe_height tall otherwise (55a2: 168x48).
   * The output stripe is always stripe_width wide x stripe_height tall;
   * the transposed case swaps source row/column axes. */
  guint rows = geom->stripe_transpose ? geom->stripe_width
                                      : geom->stripe_height;
  guint cols = geom->stripe_transpose ? geom->stripe_height
                                      : geom->stripe_width;

  for (guint r = 0; r < rows; r++)
    for (guint c = 0; c < cols; c++)
      {
        guint v = src[(r + geom->crop_y) * geom->width +
                      (c + geom->crop_x)] >> geom->squash_shift;

        if (geom->stripe_transpose)
          stripe[c * geom->stripe_width + r] =
            v > 255 ? 255 : (guint8) v;
        else
          stripe[r * geom->stripe_width + c] =
            v > 255 ? 255 : (guint8) v;
      }
}

void
goodix_tls_image_crop_stripe_8bit (const GoodixTlsImageGeometry *geom,
                                   const guint8 *full,
                                   guint8        *stripe)
{
  guint rows = geom->stripe_transpose ? geom->stripe_width
                                      : geom->stripe_height;
  guint cols = geom->stripe_transpose ? geom->stripe_height
                                      : geom->stripe_width;

  for (guint r = 0; r < rows; r++)
    for (guint c = 0; c < cols; c++)
      {
        guint8 v = full[(r + geom->crop_y) * geom->width +
                        (c + geom->crop_x)];

        if (geom->stripe_transpose)
          stripe[c * geom->stripe_width + r] = v;
        else
          stripe[r * geom->stripe_width + c] = v;
      }
}

void
goodix_tls_image_assign_stack_deltas (GSList *frames,
                                      guint   stack_step)
{
  guint idx = 0;
  for (GSList *l = frames; l != NULL; l = l->next, idx++)
    {
      struct fpi_frame *f = l->data;
      f->delta_x = 0;
      f->delta_y = idx == 0 ? 0 : (gint) stack_step;
    }
}

guint
goodix_tls_image_raw_mean (const guint16 *frame,
                           gsize          pixel_count)
{
  guint64 sum = 0;
  for (gsize i = 0; i < pixel_count; i++)
    sum += frame[i];
  return pixel_count ? (guint) (sum / pixel_count) : 0;
}

gboolean
goodix_tls_image_background_abs_diff (guint16 *frame,
                                      const guint16 *background,
                                      gsize   pixel_count)
{
  guint64 sum = 0;
  for (gsize i = 0; i < pixel_count; i++)
    {
      guint16 bg = background[i];
      frame[i] = bg > frame[i] ? bg - frame[i] : frame[i] - bg;
      sum += frame[i];
    }
  return sum != 0;
}

void
goodix_tls_image_fpn_equalize (guint8 *img,
                               guint   width,
                               guint   height,
                               guint   channels)
{
  gsize n = (gsize) width * height;
  gdouble global_sum = 0;
  gdouble global_mean;

  g_return_if_fail (img != NULL && channels > 0);
  for (gsize i = 0; i < n; i++)
    global_sum += img[i];
  global_mean = n ? global_sum / (gdouble) n : 0.0;

  for (guint ch = 0; ch < channels; ch++)
    {
      gdouble ch_sum = 0;
      gsize ch_n = 0;
      for (guint y = ch; y < height; y += channels)
        for (guint x = 0; x < width; x++)
          {
            ch_sum += img[y * width + x];
            ch_n++;
          }
      if (!ch_n)
        continue;
      {
        gdouble offset = global_mean - (ch_sum / (gdouble) ch_n);
        for (guint y = ch; y < height; y += channels)
          for (guint x = 0; x < width; x++)
            {
              gdouble v = (gdouble) img[y * width + x] + offset;
              img[y * width + x] = (guint8) CLAMP (v, 0.0, 255.0);
            }
      }
    }
}

gdouble
goodix_tls_image_ridge_validity (const guint8 *img,
                                 guint         width,
                                 guint         height,
                                 guint         min_shift,
                                 guint         max_shift)
{
  gdouble mean = 0.0;
  gdouble var = 0.0;
  gdouble best = 0.0;

  gsize total = (gsize) width * height;

  if (total == 0)
    return 0.0;

  for (gsize i = 0; i < total; i++)
    mean += img[i];
  mean /= (gdouble) total;
  for (gsize i = 0; i < total; i++)
    {
      gdouble d = img[i] - mean;
      var += d * d;
    }
  var /= (gdouble) total;
  if (var < 1e-6)
    return 0.0;

  for (guint d = min_shift; d < max_shift; d++)
    {
      gdouble acc = 0.0;
      guint cnt = 0;
      for (guint y = 0; y + d < height; y++)
        for (guint x = 0; x < width; x++)
          {
            acc += (img[x + y * width] - mean) *
                   (img[x + (y + d) * width] - mean);
            cnt++;
          }
      if (cnt)
        {
          gdouble ac = fabs ((acc / cnt) / var);
          if (ac > best)
            best = ac;
        }
    }
  for (guint d = min_shift; d < max_shift; d++)
    {
      gdouble acc = 0.0;
      guint cnt = 0;
      for (guint y = 0; y < height; y++)
        for (guint x = 0; x + d < width; x++)
          {
            acc += (img[x + y * width] - mean) *
                   (img[(x + d) + y * width] - mean);
            cnt++;
          }
      if (cnt)
        {
          gdouble ac = fabs ((acc / cnt) / var);
          if (ac > best)
            best = ac;
        }
    }
  return best;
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

gboolean
goodix_tls_image_baseline_looks_empty (const guint16 *baseline,
                                       guint          width,
                                       guint          height,
                                       guint          crop_x,
                                       guint          crop_y,
                                       gdouble        min_mean,
                                       gdouble        max_std,
                                       gdouble       *mean_out,
                                       gdouble       *std_out)
{
  gdouble sum = 0.0;
  gdouble sum_sq = 0.0;
  guint count = 0;
  gdouble mean;
  gdouble var;
  gdouble stddev;

  g_return_val_if_fail (baseline != NULL && width > 0 && height > 0, FALSE);
  if (crop_x * 2 >= width || crop_y * 2 >= height)
    {
      crop_x = 0;
      crop_y = 0;
    }

  for (guint y = crop_y; y + crop_y < height; y++)
    {
      for (guint x = crop_x; x + crop_x < width; x++)
        {
          gdouble v = (gdouble) baseline[(gsize) y * width + x];
          sum += v;
          sum_sq += v * v;
          count++;
        }
    }

  mean = count ? sum / count : 0.0;
  var = count ? (sum_sq / count) - (mean * mean) : 0.0;
  stddev = var > 0.0 ? sqrt (var) : 0.0;
  if (mean_out)
    *mean_out = mean;
  if (std_out)
    *std_out = stddev;

  if (min_mean > 0.0 && mean < min_mean)
    return FALSE;
  if (max_std > 0.0 && stddev > max_std)
    return FALSE;
  return TRUE;
}

gboolean
goodix_tls_image_cal_cache_load (const GoodixTlsCalCacheParams *params,
                                 guint16                       *baseline,
                                 GError                       **error)
{
  const gchar *magic;
  gsize pixels;
  gsize data_len;
  gsize expected_len;
  g_autofree gchar *buf = NULL;
  g_autoptr(GChecksum) ck = NULL;
  guint8 digest[GOODIX_TLS_CAL_CACHE_HASH_LEN];
  gsize digest_len = sizeof (digest);
  gsize len = 0;
  const guint8 *p;

  g_return_val_if_fail (params != NULL && params->path != NULL &&
                        baseline != NULL &&
                        params->width > 0 && params->height > 0,
                        FALSE);

  magic = params->magic ? params->magic : GOODIX_TLS_CAL_CACHE_DEFAULT_MAGIC;
  pixels = (gsize) params->width * params->height;
  data_len = pixels * sizeof (*baseline);
  expected_len = GOODIX_TLS_CAL_CACHE_HDR_LEN + data_len +
                 GOODIX_TLS_CAL_CACHE_HASH_LEN;

  if (!g_file_get_contents (params->path, &buf, &len, error))
    return FALSE;
  if (len != expected_len)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                   "calibration cache %s has unexpected size %" G_GSIZE_FORMAT
                   " (expected %" G_GSIZE_FORMAT ")",
                   params->path, len, expected_len);
      return FALSE;
    }

  p = (const guint8 *) buf;
  if (memcmp (p, magic, 8) != 0 ||
      FP_READ_UINT32_LE (p + 8)  != GOODIX_TLS_CAL_CACHE_VERSION ||
      FP_READ_UINT32_LE (p + 12) != params->width ||
      FP_READ_UINT32_LE (p + 16) != params->height ||
      FP_READ_UINT32_LE (p + 20) != params->tag_a ||
      FP_READ_UINT32_LE (p + 24) != params->tag_b)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                   "calibration cache %s header mismatch", params->path);
      return FALSE;
    }

  ck = g_checksum_new (G_CHECKSUM_SHA256);
  g_checksum_update (ck, p, GOODIX_TLS_CAL_CACHE_HDR_LEN + data_len);
  g_checksum_get_digest (ck, digest, &digest_len);
  if (digest_len != GOODIX_TLS_CAL_CACHE_HASH_LEN ||
      memcmp (digest, p + GOODIX_TLS_CAL_CACHE_HDR_LEN + data_len,
              GOODIX_TLS_CAL_CACHE_HASH_LEN) != 0)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                   "calibration cache %s checksum mismatch", params->path);
      return FALSE;
    }

  for (gsize i = 0; i < pixels; i++)
    baseline[i] = FP_READ_UINT16_LE (p + GOODIX_TLS_CAL_CACHE_HDR_LEN + i * 2);

  if (params->min_empty_mean > 0.0 || params->max_empty_std > 0.0)
    {
      gdouble mean = 0.0, stddev = 0.0;
      if (!goodix_tls_image_baseline_looks_empty (baseline,
                                                  params->width,
                                                  params->height,
                                                  params->crop_x,
                                                  params->crop_y,
                                                  params->min_empty_mean,
                                                  params->max_empty_std,
                                                  &mean, &stddev))
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                       "calibration cache %s has finger-like stats "
                       "(mean=%.1f std=%.1f)", params->path, mean, stddev);
          return FALSE;
        }
    }

  return TRUE;
}

gboolean
goodix_tls_image_cal_cache_save (const GoodixTlsCalCacheParams *params,
                                 const guint16                 *baseline,
                                 GError                       **error)
{
  const gchar *magic;
  gsize pixels;
  gsize data_len;
  gsize total_len;
  g_autofree guint8 *buf = NULL;
  g_autoptr(GChecksum) ck = NULL;
  gsize digest_len = GOODIX_TLS_CAL_CACHE_HASH_LEN;

  g_return_val_if_fail (params != NULL && params->path != NULL &&
                        baseline != NULL &&
                        params->width > 0 && params->height > 0,
                        FALSE);

  if (params->min_empty_mean > 0.0 || params->max_empty_std > 0.0)
    {
      gdouble mean = 0.0, stddev = 0.0;
      if (!goodix_tls_image_baseline_looks_empty (baseline,
                                                  params->width,
                                                  params->height,
                                                  params->crop_x,
                                                  params->crop_y,
                                                  params->min_empty_mean,
                                                  params->max_empty_std,
                                                  &mean, &stddev))
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                       "refusing to cache baseline with finger-like stats "
                       "(mean=%.1f std=%.1f)", mean, stddev);
          return FALSE;
        }
    }

  magic = params->magic ? params->magic : GOODIX_TLS_CAL_CACHE_DEFAULT_MAGIC;
  pixels = (gsize) params->width * params->height;
  data_len = pixels * sizeof (*baseline);
  total_len = GOODIX_TLS_CAL_CACHE_HDR_LEN + data_len +
              GOODIX_TLS_CAL_CACHE_HASH_LEN;
  buf = g_malloc (total_len);

  memcpy (buf, magic, 8);
  FP_WRITE_UINT32_LE (buf + 8,  GOODIX_TLS_CAL_CACHE_VERSION);
  FP_WRITE_UINT32_LE (buf + 12, params->width);
  FP_WRITE_UINT32_LE (buf + 16, params->height);
  FP_WRITE_UINT32_LE (buf + 20, params->tag_a);
  FP_WRITE_UINT32_LE (buf + 24, params->tag_b);
  for (gsize i = 0; i < pixels; i++)
    FP_WRITE_UINT16_LE (buf + GOODIX_TLS_CAL_CACHE_HDR_LEN + i * 2,
                        baseline[i]);

  ck = g_checksum_new (G_CHECKSUM_SHA256);
  g_checksum_update (ck, buf, GOODIX_TLS_CAL_CACHE_HDR_LEN + data_len);
  g_checksum_get_digest (ck, buf + GOODIX_TLS_CAL_CACHE_HDR_LEN + data_len,
                         &digest_len);

  if (!g_file_set_contents (params->path, (const gchar *) buf, total_len, error))
    return FALSE;
  g_chmod (params->path, 0600);
  return TRUE;
}
