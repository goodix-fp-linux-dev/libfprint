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


gboolean
goodix55a2_unpack_frame (const guint8 *packed,
                         gsize         packed_len,
                         guint16      *image,
                         GError      **error)
{
  return goodix_tls_image_unpack_frame (&GOODIX_TLS_IMAGE_GEOMETRY_55A2,
                                        packed, packed_len, image, error);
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
  goodix_tls_image_crop_stripe_8bit (&GOODIX_TLS_IMAGE_GEOMETRY_55A2,
                                     full, stripe);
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

gboolean
goodix55a2_error_is_recoverable_usb (const GError *error)
{
  if (error == NULL)
    return FALSE;

  /* GUsb reports a disconnected or autosuspended device as NO_DEVICE;
   * timeouts and generic IO failures are likewise transient transport
   * faults. Protocol and application errors are not recoverable here. */
  return g_error_matches (error, G_USB_DEVICE_ERROR,
                          G_USB_DEVICE_ERROR_NO_DEVICE) ||
         g_error_matches (error, G_USB_DEVICE_ERROR,
                          G_USB_DEVICE_ERROR_IO) ||
         g_error_matches (error, G_USB_DEVICE_ERROR,
                          G_USB_DEVICE_ERROR_TIMED_OUT) ||
         g_error_matches (error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT);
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
  g_return_val_if_fail (frames != NULL, NULL);

  /* Frames are already motion-distinct stripes. Stack them edge-to-edge with a
   * fixed one-stripe step; cross-correlation is unreliable on the periodic
   * ridge pattern and collapses/zig-zags the image. */
  goodix_tls_image_assign_stack_deltas (frames,
                                        GOODIX55A2_STRIPE_HEIGHT);

  return fpi_assemble_frames (&context, frames);
}
