/*
 * Goodix host-TLS sensor family - shared image algorithm core.
 *
 * Geometry-independent pixel/statistics math shared by the Goodix
 * non-MoC USB sensors (GF3206/55a2, 55x4, 511x, ...): per-pixel median
 * calibration, calibration stability, flat-field correction, 1%/99%
 * percentile normalization, finger metrics, 8-bit contrast stretch and
 * mean-absolute-difference. Sensor-layout-specific unpacking, cropping
 * and stripe assembly stay in the per-device profiles.
 *
 * Callers bind the pixel counts and dimensions of their sensor; the
 * algorithms themselves are byte-identical to the original 55a2
 * implementations. Behavior is pinned by tests/test-goodix55a2.c.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#pragma once

#include <glib.h>

#define GOODIX_TLS_IMAGE_MAX_VALUE 4095
#define GOODIX_TLS_Q13_ONE 8192

/* 5/95 percentile contrast stretch on an 8-bit buffer of length n. */
void    goodix_tls_image_contrast_stretch (guint8 *img, gsize n);

/* Mean absolute difference of two equal-length 8-bit buffers (integer mean). */
guint   goodix_tls_image_mean_abs_diff (const guint8 *a, const guint8 *b, gsize n);

/* 1%/99% percentile linear stretch of a 12-bit frame to 8-bit.
 * Percentiles are computed over the interior [border .. width-border) x
 * [border .. height-border); output is written for all width*height pixels. */
void    goodix_tls_image_normalize_u16 (const guint16 *src, guint width, guint height,
                                        guint border, guint8 *dst);

/* Mean + fraction of interior pixels above active_threshold. */
void    goodix_tls_image_finger_metrics (const guint16 *frame, guint width, guint height,
                                          guint border, guint active_threshold,
                                          gdouble *mean, gdouble *active_fraction);

/* Per-pixel median over an odd number of frames, each pixel_count u16. */
gboolean goodix_tls_image_build_calibration (const guint16 *frames, guint frame_count,
                                             gsize pixel_count, guint16 *baseline,
                                             GError **error);

/* Median-of-frame mean-absolute-deviation stability over the interior. */
gboolean goodix_tls_image_calibration_stable (const guint16 *frames, guint frame_count,
                                               guint width, guint height, guint border,
                                               gsize pixel_count, const guint16 *baseline,
                                               gdouble maximum_mean_deviation,
                                               GError **error);

/* Baseline subtraction + Q13 gain, clamped to GOODIX_TLS_IMAGE_MAX_VALUE. */
void    goodix_tls_image_flat_field (const guint16 *raw, const guint16 *baseline,
                                     const guint16 *gain_q13, guint16 *corrected,
                                     gsize pixel_count, guint q13_one);
