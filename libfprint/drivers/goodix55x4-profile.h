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

#define GOODIX55X4_WIDTH        56
#define GOODIX55X4_HEIGHT       176
#define GOODIX55X4_FRAME_SIZE   (GOODIX55X4_WIDTH * GOODIX55X4_HEIGHT)
#define GOODIX55X4_RAW_FRAME_SIZE (GOODIX55X4_HEIGHT * GOODIX55X4_WIDTH / 4 * 6)

#define GOODIX55X4_CROP         4
#define GOODIX55X4_OUT_WIDTH    (GOODIX55X4_WIDTH - 2 * GOODIX55X4_CROP)   /* 48 */
#define GOODIX55X4_OUT_HEIGHT   (GOODIX55X4_HEIGHT - 2 * GOODIX55X4_CROP) /* 168 */
#define GOODIX55X4_STRIPE_WIDTH  GOODIX55X4_OUT_HEIGHT /* 168 */
#define GOODIX55X4_STRIPE_HEIGHT GOODIX55X4_OUT_WIDTH  /* 48 */

#define GOODIX55X4_PSK_LEN     32
#define GOODIX55X4_CONFIG_LEN  256
#define GOODIX55X4_RESET_NUMBER 1024
#define GOODIX55X4_PSK_FLAGS   0xbb020007u

extern const GoodixTlsImageGeometry GOODIX55X4_GEOMETRY;
extern const guint8 goodix55x4_psk_0[GOODIX55X4_PSK_LEN];
extern const guint8 goodix55x4_config[GOODIX55X4_CONFIG_LEN];
extern const guint8 goodix55x4_fdt_mode[26];
extern const guint8 goodix55x4_fdt_mode2[26];
extern const guint8 goodix55x4_fdt_down[26];
extern const guint8 goodix55x4_fdt_up[26];
