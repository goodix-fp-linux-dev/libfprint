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

/* --- geometry descriptor (see docs/goodix-tls-unification/55x4-geometry-core-spec.md §2) --- */
typedef enum {
  GOODIX_TLS_GEOM_WIRE_ROW_MAJOR = 0,
  GOODIX_TLS_GEOM_WIRE_TRANSPOSED  = 1,
} GoodixTlsImageWireOrientation;

typedef enum {
  GOODIX_TLS_INPUT_U16_SHIFT = 0,
  GOODIX_TLS_INPUT_U16_FLATFIELD = 1,
} GoodixTlsImageInputKind;

typedef struct {
  guint packed_group_bytes;
  guint pixels_per_group;
  guint groups_per_row;
  guint tail_pixel_count;
  guint8 tail_byte_offsets[4];
  guint row_bytes;
  guint wire_rows;
  guint header_bytes;
  guint trailer_bytes;
  guint width;
  guint height;
  GoodixTlsImageWireOrientation wire_orientation;
  GoodixTlsImageInputKind input_kind;
  guint squash_shift;
  guint crop_x, crop_y;
  guint stripe_width, stripe_height;
  gboolean stripe_transpose;
  guint stack_step;
} GoodixTlsImageGeometry;

extern const GoodixTlsImageGeometry GOODIX_TLS_IMAGE_GEOMETRY_55A2;

void    goodix_tls_image_unpack_group (const guint8 *packed, guint16 pixels[4]);
gboolean goodix_tls_image_unpack_frame (const GoodixTlsImageGeometry *geom,
                                        const guint8 *packed, gsize packed_len,
                                        guint16 *image, GError **error);
void    goodix_tls_image_crop_stripe_u16 (const GoodixTlsImageGeometry *geom,
                                          const guint16 *src, guint8 *stripe);
void    goodix_tls_image_crop_stripe_8bit (const GoodixTlsImageGeometry *geom,
                                           const guint8 *full, guint8 *stripe);
void    goodix_tls_image_assign_stack_deltas (GSList *frames, guint stack_step);
guint   goodix_tls_image_raw_mean (const guint16 *frame, gsize pixel_count);
gboolean goodix_tls_image_background_abs_diff (guint16 *frame,
                                               const guint16 *background,
                                               gsize pixel_count);
void    goodix_tls_image_fpn_equalize (guint8 *img, guint width, guint height,
                                       guint channels);
void    goodix_tls_image_percentile_stretch (guint8 *img, gsize n,
                                             gdouble lo_percentile,
                                             gdouble hi_percentile);
gdouble goodix_tls_image_ridge_validity (const guint8 *img, guint width,
                                          guint height, guint min_shift,
                                          guint max_shift);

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

/* Least-squares flat-field fit + min-max stretch: fit
 * frame ~= a * reference + b over all pixels, subtract the fitted line,
 * then stretch the residual linearly to 8 bits. Used by the 533c and
 * 581a pipelines (both independently converged on this); a degenerate
 * reference (zero variance) yields a=0, b=mean(frame). */
void    goodix_tls_image_flat_field_fit (const guint16 *frame,
                                         const guint16 *reference,
                                         gsize          count,
                                         guint8        *out);

/* Persistent empty-sensor calibration cache parameters.
 * Format (LE): 8-byte magic + 5*u32 (version=1, width, height, tag_a, tag_b)
 * + (width*height)*u16 baseline + 32-byte SHA-256 over header+baseline.
 * Set min_empty_mean/max_empty_std to 0.0 to disable the empty-sensor guard
 * on sensors whose baseline range has not been measured on hardware. */
typedef struct {
  const gchar *path;
  const gchar *magic;           /* 8 bytes; NULL -> "GXTLSCL1" */
  guint        width;
  guint        height;
  guint        crop_x;
  guint        crop_y;
  guint32      tag_a;           /* sensor-specific tag (e.g. OTP tcode) */
  guint32      tag_b;           /* sensor-specific tag (e.g. OTP fdt_delta) */
  gdouble      min_empty_mean;  /* 0.0 = disabled */
  gdouble      max_empty_std;   /* 0.0 = disabled */
} GoodixTlsCalCacheParams;

gboolean goodix_tls_image_baseline_looks_empty (const guint16 *baseline,
                                                guint          width,
                                                guint          height,
                                                guint          crop_x,
                                                guint          crop_y,
                                                gdouble        min_mean,
                                                gdouble        max_std,
                                                gdouble       *mean_out,
                                                gdouble       *std_out);

gboolean goodix_tls_image_cal_cache_load (const GoodixTlsCalCacheParams *params,
                                          guint16                       *baseline,
                                          GError                       **error);

gboolean goodix_tls_image_cal_cache_save (const GoodixTlsCalCacheParams *params,
                                          const guint16                 *baseline,
                                          GError                       **error);
