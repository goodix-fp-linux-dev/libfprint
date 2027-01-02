/*
 * Goodix 27c6:55b4 / 27c6:55a4 (55x4 family) — static profile data.
 *
 * Geometry descriptor, FDT payloads, config blob and PSK reference hash.
 * Kept separate from goodix55x4.c so the unit test can link the profile
 * data without pulling in the GObject driver (and so a future 511
 * profile can follow the same shape).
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
#include "fpi-device.h"

/* Claimed USB PIDs. 5584 is claimed by the same driver on the same
 * 55x4 pipeline as 55b4/55a4: the original GuNanOvO driver used one
 * driver for all three, confirmed on a Lenovo IdeaPad 530S-14IKB
 * (GuNanOvO/goodix-55x4-linux#5). No separate geometry/PSK constants
 * exist for 5584 — see the UNVALIDATED note below. */
#define GOODIX55X4_VID           0x27c6u
#define GOODIX55X4_PID_55B4      0x55b4u
#define GOODIX55X4_PID_55A4      0x55a4u
#define GOODIX55X4_PID_5584      0x5584u

/* The driver's id_table, kept here (not static in goodix55x4.c) so
 * the unit test can link the profile alone and assert the claim set. */
extern const FpIdEntry goodix55x4_id_table[];

#define GOODIX55X4_WIDTH        56
#define GOODIX55X4_HEIGHT       176
#define GOODIX55X4_FRAME_SIZE   (GOODIX55X4_WIDTH * GOODIX55X4_HEIGHT)
#define GOODIX55X4_RAW_FRAME_SIZE (GOODIX55X4_HEIGHT * GOODIX55X4_WIDTH / 4 * 6)

#define GOODIX55X4_CROP         4
#define GOODIX55X4_OUT_WIDTH    (GOODIX55X4_WIDTH - 2 * GOODIX55X4_CROP)   /* 48 */
#define GOODIX55X4_OUT_HEIGHT   (GOODIX55X4_HEIGHT - 2 * GOODIX55X4_CROP) /* 168 */
#define GOODIX55X4_STRIPE_WIDTH  GOODIX55X4_OUT_HEIGHT /* 168 */
#define GOODIX55X4_STRIPE_HEIGHT GOODIX55X4_OUT_WIDTH  /* 48 */

/* Opt-in LSQ flat-field mode for process_frame (goodix55x4.c).
 * When 1, the empty-frame background subtraction is replaced by
 * goodix_tls_image_flat_field_fit() (least-squares fit of frame
 * against empty_img, residual min-max stretched to 8 bits) and the
 * stripe is cropped from that 8-bit result with
 * goodix_tls_image_crop_stripe_8bit() (no >>4 squash). When 0 (the
 * default) process_frame keeps its exact current behaviour:
 * background_abs_diff + crop_stripe_u16 (>>4).
 *
 * Hardware-validation gate: keep 0 until the LSQ variant is validated
 * on a real 55x4/55b4/55a4 device or capture. No hardware has been
 * available, so flipping this flag is unvalidated by definition.
 * Override at compile time with -DGOODIX55X4_LSQ_FLAT_FIELD=1 for
 * hardware trials only; never ship the default as 1. */
#ifndef GOODIX55X4_LSQ_FLAT_FIELD
#define GOODIX55X4_LSQ_FLAT_FIELD 0
#endif

#define GOODIX55X4_PSK_LEN     32
#define GOODIX55X4_CONFIG_LEN  256
#define GOODIX55X4_RESET_NUMBER 1024
#define GOODIX55X4_PSK_FLAGS   0xbb020007u

/* UNVALIDATED ON HARDWARE: no 55x4/55b4/55a4 (and no 5584) device or
 * capture is available in this tree. The 5584 claim relies on the
 * GuNanOvO issue #5 report above (IdeaPad 530S-14IKB, enroll/verify/PAM);
 * its geometry/PSK values are pinned to the shared 55x4 values by
 * test_55x4_pid_5584_shared_profile, not by any hardware capture. */

extern const GoodixTlsImageGeometry GOODIX55X4_GEOMETRY;
extern const guint8 goodix55x4_psk_0[GOODIX55X4_PSK_LEN];
extern const guint8 goodix55x4_config[GOODIX55X4_CONFIG_LEN];
extern const guint8 goodix55x4_fdt_mode[26];
extern const guint8 goodix55x4_fdt_mode2[26];
extern const guint8 goodix55x4_fdt_down[26];
extern const guint8 goodix55x4_fdt_up[26];
