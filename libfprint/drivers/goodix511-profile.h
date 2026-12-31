/*
 * Goodix 27c6:5110 / 27c6:5117 (511 family) — static profile data.
 *
 * Geometry descriptor, FDT payload, 256-byte config blob and the
 * vendor-default PSK reference. Kept separate from goodix511.c so the
 * unit test can link the profile data without pulling in the GObject
 * driver.
 *
 * Both PIDs share one profile: the survey source (PR #50) lists
 * 27c6:5110 and 27c6:5117 in a single id_table with no per-PID
 * branching anywhere in the driver, the config, the PSK constants or
 * the image pipeline.
 *
 * Copyright (C) 2021 Alexander Meiler, Matthieu CHARETTE, Alireza S.N.
 * Copyright (C) 2026 Elvin Starry (port)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#pragma once

#include <glib.h>

#include "goodix-tls-image.h"

/* Sensor scan window: 88x80 wire pixels, 4 pixels per 6-byte group. */
#define GOODIX511_WIDTH        64
#define GOODIX511_HEIGHT       80
#define GOODIX511_SCAN_WIDTH   88
#define GOODIX511_SCAN_HEIGHT  80
#define GOODIX511_FRAME_SIZE   (GOODIX511_SCAN_WIDTH * GOODIX511_SCAN_HEIGHT)
/* Header + rows only; the wire frame adds a 5-byte trailer. */
#define GOODIX511_PACKED_SIZE \
  (8 + (GOODIX511_SCAN_HEIGHT * GOODIX511_SCAN_WIDTH) / 4 * 6)
#define GOODIX511_RAW_FRAME_SIZE (GOODIX511_PACKED_SIZE + 5)

#define GOODIX511_PSK_LEN      32
#define GOODIX511_CONFIG_LEN   256
#define GOODIX511_RESET_NUMBER 2048
#define GOODIX511_PSK_FLAGS    0xbb020003u
#define GOODIX511_FIRMWARE_VERSION "GF_ST411SEC_APP_12117"

/* Opt-in LSQ flat-field mode for process_frame (goodix511.c).
 * When 1, the calibration-frame subtraction + squash_frame_linear
 * is replaced by goodix_tls_image_flat_field_fit() (least-squares fit
 * of frame against calibration_img, residual min-max stretched to 8
 * bits) and the 64x80 window is cropped from that 8-bit result with
 * crop_frame(). When 0 (the default) process_frame keeps its exact
 * current behaviour: signed calibration subtraction clamped at zero
 * + squash_frame_linear.
 *
 * Hardware-validation gate: keep 0 until the LSQ variant is
 * validated on a real 5110/5117 device or capture. No hardware has
 * been available, so flipping this flag is unvalidated by
 * definition. Override at compile time with
 * -DGOODIX511_LSQ_FLAT_FIELD=1 for hardware trials only; never ship
 * the default as 1. */
#ifndef GOODIX511_LSQ_FLAT_FIELD
#define GOODIX511_LSQ_FLAT_FIELD 0
#endif

/* Opt-in best-of-N burst selection (goodix511.c). When 1, verify /
 * enroll capture up to GOODIX511_FRAMES_PER_TOUCH frames, score each
 * processed 8-bit image by MAD (goodix_tls_image_mean_abs_diff)
 * against the previous frame (or the calibration frame for the
 * first), keep the best via goodix_tls_bestofn, then deliver.
 * When 0 (the default) the single-frame process+deliver path is
 * unchanged. Driver-level, not global. Override at compile time
 * with -DGOODIX511_BEST_OF_N=1 for hardware trials only; unvalidated
 * on hardware. */
#ifndef GOODIX511_BEST_OF_N
#define GOODIX511_BEST_OF_N 0
#endif
#define GOODIX511_FRAMES_PER_TOUCH 3

extern const GoodixTlsImageGeometry GOODIX511_GEOMETRY;
extern const guint8 goodix511_psk_0[GOODIX511_PSK_LEN];
extern const guint8 goodix511_config[GOODIX511_CONFIG_LEN];
extern const guint8 goodix511_fdt_mode[13];
