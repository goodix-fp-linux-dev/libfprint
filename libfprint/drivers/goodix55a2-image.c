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
#include "goodix-tls-image.h"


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

/* The geometry-independent image math lives in goodix-tls-image.c; these
 * wrappers bind the GF3206 dimensions/constants so driver and tests keep
 * calling the 55a2 API. */

gboolean
goodix55a2_build_calibration (const guint16 *frames,
                              guint          frame_count,
                              guint16       *baseline,
                              GError       **error)
{
  return goodix_tls_image_build_calibration (frames, frame_count,
                                             GOODIX55A2_IMAGE_PIXELS,
                                             baseline, error);
}

gboolean
goodix55a2_calibration_is_stable (const guint16 *frames,
                                  guint          frame_count,
                                  const guint16 *baseline,
                                  gdouble        maximum_mean_deviation,
                                  GError       **error)
{
  return goodix_tls_image_calibration_stable (frames, frame_count,
                                              GOODIX55A2_IMAGE_WIDTH,
                                              GOODIX55A2_IMAGE_HEIGHT, 1,
                                              GOODIX55A2_IMAGE_PIXELS,
                                              baseline,
                                              maximum_mean_deviation, error);
}

void
goodix55a2_flat_field (const guint16 *raw,
                       const guint16 *baseline,
                       const guint16 *kr_q13,
                       guint16       *corrected)
{
  goodix_tls_image_flat_field (raw, baseline, kr_q13, corrected,
                               GOODIX55A2_IMAGE_PIXELS,
                               GOODIX55A2_Q13_ONE);
}

void
goodix55a2_normalize (const guint16 *corrected,
                      guint8        *image)
{
  goodix_tls_image_normalize_u16 (corrected, GOODIX55A2_IMAGE_WIDTH,
                                  GOODIX55A2_IMAGE_HEIGHT, 1, image);
}

void
goodix55a2_finger_metrics (const guint16 *corrected,
                           gdouble       *mean,
                           gdouble       *active_fraction)
{
  goodix_tls_image_finger_metrics (corrected, GOODIX55A2_IMAGE_WIDTH,
                                   GOODIX55A2_IMAGE_HEIGHT, 1, 24,
                                   mean, active_fraction);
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
  goodix_tls_image_contrast_stretch (stripe, GOODIX55A2_STRIPE_PIXELS);
}

guint
goodix55a2_stripe_mad (const guint8 *a,
                       const guint8 *b)
{
  return goodix_tls_image_mean_abs_diff (a, b, GOODIX55A2_STRIPE_PIXELS);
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
