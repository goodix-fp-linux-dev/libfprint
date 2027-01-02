/*
 * Goodix 27c6:533c — static profile data.
 *
 * Geometry descriptor, 256-byte vendor config blob and PSK reference
 * values. Kept separate from goodix533c.c so the unit test can link the
 * profile data without pulling in the GObject driver.
 *
 * Hardware-verified on real 27c6:533c hardware (fork of daemonhorn,
 * PR #40). Opt-in only, not in default_drivers.
 *
 * Copyright (C) 2026 libfprint contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#pragma once

#include <glib.h>

#include "../goodix-tls-image.h"

#define GOODIX533C_WIDTH        (108)
#define GOODIX533C_HEIGHT       (88)
#define GOODIX533C_FRAME_SIZE   (GOODIX533C_WIDTH * GOODIX533C_HEIGHT)
#define GOODIX533C_RAW_FRAME_SIZE (GOODIX533C_WIDTH * GOODIX533C_HEIGHT * 3 / 2)

#define GOODIX533C_PSK_LEN     32
#define GOODIX533C_CONFIG_LEN  256
#define GOODIX533C_PSK_FLAGS   0xbb020001u

/* Expected PSK hash (SHA-256 of the all-zero PSK). The device returns the
 * hash directly in the preset-PSK-read reply; the driver only compares,
 * never writes a PSK. */
#define GOODIX533C_PSK_HASH_HEX \
  "66687aadf862bd776c8fc18b8e9f8e20089714856ee233b3902a591d0d5f2925"

extern const GoodixTlsImageGeometry GOODIX533C_GEOMETRY;
extern const guint8 goodix533c_config[GOODIX533C_CONFIG_LEN];
extern const guint8 goodix533c_psk_hash[GOODIX533C_PSK_LEN];
extern const guint8 goodix533c_psk_zero[GOODIX533C_PSK_LEN];
