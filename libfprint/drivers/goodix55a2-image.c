/*
 * Goodix GF3206 image and protocol helpers
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "goodix55a2.h"

#include "fpi-assembling.h"
#include "fpi-byte-utils.h"
#include "fpi-device.h"

#include <math.h>
#include <string.h>


gboolean
goodix55a2_select_bulk_endpoints (const guint8 *addresses,
                                  gsize         address_count,
                                  guint8       *bulk_in,
                                  guint8       *bulk_out,
                                  GError      **error)
{
  guint8 selected_in = 0;
  guint8 selected_out = 0;

  for (gsize i = 0; i < address_count; i++)
    {
      guint8 address = addresses[i];
      guint8 *selected = address & 0x80 ? &selected_in : &selected_out;

      if ((address & 0x0f) == 0 || *selected != 0)
        {
          g_set_error_literal (error, FP_DEVICE_ERROR,
                               FP_DEVICE_ERROR_NOT_SUPPORTED,
                               "GF3206 USB endpoints are ambiguous");
          return FALSE;
        }
      *selected = address;
    }

  if (!selected_in || !selected_out)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR,
                           FP_DEVICE_ERROR_NOT_SUPPORTED,
                           "GF3206 USB bulk endpoints are missing");
      return FALSE;
    }

  *bulk_in = selected_in;
  *bulk_out = selected_out;
  return TRUE;
}


static void
unpack_group (const guint8 *packed,
              guint16      *pixels)
{
  pixels[0] = ((packed[0] & 0x0f) << 8) | packed[1];
  pixels[1] = (packed[3] << 4) | (packed[0] >> 4);
  pixels[2] = ((packed[5] & 0x0f) << 8) | packed[2];
  pixels[3] = (packed[4] << 4) | (packed[5] >> 4);
}

gboolean
goodix55a2_unpack_frame (const guint8 *packed,
                         gsize         packed_len,
                         guint16      *image,
                         GError      **error)
{
  if (packed_len != GOODIX55A2_PACKED_FRAME_SIZE)
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                   "Invalid GF3206 packed frame length %" G_GSIZE_FORMAT,
                   packed_len);
      return FALSE;
    }

  for (guint wire_y = 0; wire_y < GOODIX55A2_IMAGE_WIDTH; wire_y++)
    {
      const guint8 *row = packed + wire_y * GOODIX55A2_WIRE_ROW_BYTES;
      guint active_x = 0;

      for (guint offset = 0; offset < 78; offset += 6)
        {
          guint16 pixels[4];

          unpack_group (row + offset, pixels);
          for (guint i = 0; i < G_N_ELEMENTS (pixels); i++)
            image[(active_x + i) * GOODIX55A2_IMAGE_WIDTH + wire_y] = pixels[i];
          active_x += G_N_ELEMENTS (pixels);
        }

      image[52 * GOODIX55A2_IMAGE_WIDTH + wire_y] =
        ((row[78] & 0x0f) << 8) | row[79];
      image[53 * GOODIX55A2_IMAGE_WIDTH + wire_y] =
        (row[81] << 4) | (row[78] >> 4);
    }

  return TRUE;
}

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
goodix55a2_build_calibration (const guint16 *frames,
                              guint          frame_count,
                              guint16       *baseline,
                              GError       **error)
{
  g_autofree guint16 *samples = NULL;

  if (frame_count == 0 || !(frame_count & 1))
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_DATA_INVALID,
                           "GF3206 calibration requires an odd number of frames");
      return FALSE;
    }

  samples = g_new (guint16, frame_count);
  for (guint pixel = 0; pixel < GOODIX55A2_IMAGE_PIXELS; pixel++)
    {
      for (guint frame = 0; frame < frame_count; frame++)
        samples[frame] = frames[frame * GOODIX55A2_IMAGE_PIXELS + pixel];

      qsort (samples, frame_count, sizeof (*samples), compare_u16);
      baseline[pixel] = samples[frame_count / 2];
    }

  return TRUE;
}

gboolean
goodix55a2_calibration_is_stable (const guint16 *frames,
                                  guint          frame_count,
                                  const guint16 *baseline,
                                  gdouble        maximum_mean_deviation,
                                  GError       **error)
{
  g_autofree gdouble *frame_deviations = g_new (gdouble, frame_count);

  for (guint frame = 0; frame < frame_count; frame++)
    {
      guint64 deviation = 0;
      guint count = 0;

      for (guint y = 1; y + 1 < GOODIX55A2_IMAGE_HEIGHT; y++)
        for (guint x = 1; x + 1 < GOODIX55A2_IMAGE_WIDTH; x++)
          {
            guint index = y * GOODIX55A2_IMAGE_WIDTH + x;
            guint16 value = frames[frame * GOODIX55A2_IMAGE_PIXELS + index];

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
                   "GF3206 calibration frames are not stable "
                   "(median deviation %.1f, max %.1f; limit %.1f)",
                   frame_deviations[frame_count / 2],
                   frame_deviations[frame_count - 1],
                   maximum_mean_deviation);
      return FALSE;
    }

  return TRUE;
}

void
goodix55a2_flat_field (const guint16 *raw,
                       const guint16 *baseline,
                       const guint16 *kr_q13,
                       guint16       *corrected)
{
  for (guint i = 0; i < GOODIX55A2_IMAGE_PIXELS; i++)
    {
      guint denominator = kr_q13 && kr_q13[i] ? kr_q13[i] : GOODIX55A2_Q13_ONE;
      guint signal = baseline[i] > raw[i] ? baseline[i] - raw[i] : 0;
      guint64 value = (guint64) signal * GOODIX55A2_Q13_ONE + denominator / 2;

      corrected[i] = MIN (value / denominator, 4095);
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

  for (guint value = 0; value <= 4095; value++)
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
goodix55a2_normalize (const guint16 *corrected,
                      guint8        *image)
{
  guint histogram[4096] = { 0 };
  guint nonzero = 0;
  guint interior = 0;
  gdouble low;
  gdouble high;

  for (guint y = 1; y + 1 < GOODIX55A2_IMAGE_HEIGHT; y++)
    for (guint x = 1; x + 1 < GOODIX55A2_IMAGE_WIDTH; x++)
      {
        guint16 value = MIN (corrected[y * GOODIX55A2_IMAGE_WIDTH + x], 4095);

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
      memset (image, 0, GOODIX55A2_IMAGE_PIXELS);
      return;
    }

  for (guint i = 0; i < GOODIX55A2_IMAGE_PIXELS; i++)
    {
      gdouble scaled = (corrected[i] - low) * 255.0 / (high - low);

      image[i] = CLAMP ((gint) nearbyint (scaled), 0, 255);
    }
}

void
goodix55a2_finger_metrics (const guint16 *corrected,
                           gdouble       *mean,
                           gdouble       *active_fraction)
{
  guint64 sum = 0;
  guint active = 0;
  guint count = 0;

  for (guint y = 1; y + 1 < GOODIX55A2_IMAGE_HEIGHT; y++)
    for (guint x = 1; x + 1 < GOODIX55A2_IMAGE_WIDTH; x++)
      {
        guint16 value = corrected[y * GOODIX55A2_IMAGE_WIDTH + x];

        sum += value;
        active += value > 24;
        count++;
      }

  *mean = (gdouble) sum / count;
  *active_fraction = (gdouble) active / count;
}

void
goodix55a2_crop_stripe (const guint8 *full,
                        guint8       *stripe)
{
  g_return_if_fail (full != NULL && stripe != NULL);

  /* full is a 176x54 row-major 8-bit image; drop the bogus edge rows/cols. */
  for (guint y = 0; y < GOODIX55A2_STRIPE_HEIGHT; y++)
    for (guint x = 0; x < GOODIX55A2_STRIPE_WIDTH; x++)
      stripe[y * GOODIX55A2_STRIPE_WIDTH + x] =
        full[(y + GOODIX55A2_STRIPE_CROP_Y) * GOODIX55A2_IMAGE_WIDTH +
             (x + GOODIX55A2_STRIPE_CROP_X)];
}

void
goodix55a2_stripe_contrast (guint8 *stripe)
{
  guint hist[256] = { 0 };
  guint px = GOODIX55A2_STRIPE_PIXELS;
  guint lo = 0, hi = 255, cum = 0;

  g_return_if_fail (stripe != NULL);

  /* Per-stripe 5/95 percentile stretch so NBIS gets strong ridge contrast. */
  for (guint i = 0; i < px; i++)
    hist[stripe[i]]++;
  for (guint v = 0; v < 256; v++)
    {
      cum += hist[v];
      if (lo == 0 && cum >= px * 5 / 100)
        lo = v;
      if (cum >= px * 95 / 100)
        {
          hi = v;
          break;
        }
    }
  if (hi <= lo)
    hi = lo + 1;

  for (guint i = 0; i < px; i++)
    {
      gint v = ((gint) stripe[i] - (gint) lo) * 255 /
               ((gint) hi - (gint) lo);
      stripe[i] = (guint8) CLAMP (v, 0, 255);
    }
}

guint
goodix55a2_stripe_mad (const guint8 *a,
                       const guint8 *b)
{
  guint64 sum = 0;

  g_return_val_if_fail (a != NULL && b != NULL, 0);

  for (guint i = 0; i < GOODIX55A2_STRIPE_PIXELS; i++)
    sum += a[i] > b[i] ? a[i] - b[i] : b[i] - a[i];

  return (guint) (sum / GOODIX55A2_STRIPE_PIXELS);
}

static unsigned char
swipe_get_pixel (struct fpi_frame_asmbl_ctx *ctx,
                 struct fpi_frame           *frame,
                 unsigned int                x,
                 unsigned int                y)
{
  return frame->data[y * ctx->frame_width + x];
}

FpImage *
goodix55a2_assemble_swipe (GSList *frames)
{
  struct fpi_frame_asmbl_ctx context = {
    .frame_width = GOODIX55A2_STRIPE_WIDTH,
    .frame_height = GOODIX55A2_STRIPE_HEIGHT,
    .image_width = GOODIX55A2_STRIPE_WIDTH,
    .get_pixel = swipe_get_pixel,
  };
  guint idx = 0;

  g_return_val_if_fail (frames != NULL, NULL);

  /* Frames are already motion-distinct stripes. Stack them edge-to-edge with a
   * fixed one-stripe step; cross-correlation is unreliable on the periodic
   * ridge pattern and collapses/zig-zags the image. */
  for (GSList *l = frames; l != NULL; l = l->next, idx++)
    {
      struct fpi_frame *f = l->data;

      f->delta_x = 0;
      f->delta_y = idx == 0 ? 0 : GOODIX55A2_STRIPE_HEIGHT;
    }

  return fpi_assemble_frames (&context, frames);
}
