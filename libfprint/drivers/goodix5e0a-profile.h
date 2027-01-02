/*
 * Goodix 27c6:5e0a (GM168SEC, fw 10034/10036) — static profile data.
 *
 * Geometry descriptor, PSK, FDT tables, config blob and wire payloads
 * carried over from PR #42 (jitendradara12 goodixtls5e0a). Kept
 * separate from goodix5e0a.c so the unit test can link the profile
 * data without pulling in the GObject driver.
 *
 * UNVALIDATED ON HARDWARE: no 5e0a device or capture exists in this
 * tree. Opt-in only.
 *
 * Copyright (C) 2026 The libfprint Goodix 5e0a contributors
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

#define GOODIX5E0A_INTERFACE 0
#define GOODIX5E0A_EP_IN     (0x3 | 0x80)
#define GOODIX5E0A_EP_OUT    (0x1 | 0x00)

#define GOODIX5E0A_FIRMWARE_VERSION "GFUSB_GM168SEC_APP_10036"
#define GOODIX5E0A_PSK_FLAGS        0xbb020001u
#define GOODIX5E0A_RESET_NUMBER     2048

/* Native sensor frame: 64 x 80, row-major, packed 6 bytes / 4 pixels. */
#define GOODIX5E0A_WIDTH        64
#define GOODIX5E0A_HEIGHT       80
#define GOODIX5E0A_SCAN_WIDTH   GOODIX5E0A_WIDTH
#define GOODIX5E0A_SCAN_HEIGHT  GOODIX5E0A_HEIGHT
#define GOODIX5E0A_FRAME_SIZE   (GOODIX5E0A_WIDTH * GOODIX5E0A_HEIGHT)
/* Wire frame: 80 blocks of 132 bytes, of which 96 are packed pixel
 * bytes (16 groups), plus a 4-byte footer. */
#define GOODIX5E0A_FRAME_BLOCKS 80
#define GOODIX5E0A_BLOCK_BYTES 132
#define GOODIX5E0A_BLOCK_ACTIVE_BYTES 96
#define GOODIX5E0A_ACT_BYTES (GOODIX5E0A_FRAME_BLOCKS * GOODIX5E0A_BLOCK_ACTIVE_BYTES)
#define GOODIX5E0A_FRAME_WIRE_BYTES (GOODIX5E0A_FRAME_BLOCKS * GOODIX5E0A_BLOCK_BYTES + 4)

/* Output after 2x bilinear upscale. */
#define GOODIX5E0A_SCALED_WIDTH  128
#define GOODIX5E0A_SCALED_HEIGHT 160

#define GOODIX5E0A_CONTRAST_GAIN 1.0f
#define GOODIX5E0A_ENROLL_MIN_MINUTIAE 12
#define GOODIX5E0A_FRAMES_PER_TOUCH 3

/* Driver-level opt-in for best-of-N burst selection (verify/identify
 * keep the best of GOODIX5E0A_FRAMES_PER_TOUCH frames by minutiae
 * count, via goodix_tls_bestofn). Default 1: this driver has always
 * burst-captured. Set to 0 (e.g. -Dcpp_args=-DGOODIX5E0A_BEST_OF_N=0)
 * to use the old single-frame path instead: process one frame and
 * deliver it immediately, no burst. Enroll is unaffected either
 * way (it always delivers every frame subject to its minutiae floor).
 * Driver-level, not global: other Goodix drivers are unaffected. */
#ifndef GOODIX5E0A_BEST_OF_N
#define GOODIX5E0A_BEST_OF_N 1
#endif

/* AFE gain/exposure register (PR #42, unused by this port: kept for
 * parity/documentation only). */
#define GOODIX5E0A_REG_GAIN_EXPOSURE 0x022c

#define GOODIX5E0A_PSK_LEN    32
#define GOODIX5E0A_CONFIG_LEN 256

extern const GoodixTlsImageGeometry GOODIX5E0A_GEOMETRY;
extern const guint8 goodix5e0a_psk[GOODIX5E0A_PSK_LEN];
extern const guint8 goodix5e0a_config[GOODIX5E0A_CONFIG_LEN];
extern const guint8 goodix5e0a_query_ae[3];
extern const guint8 goodix5e0a_session_d6[2];
extern const guint8 goodix5e0a_img_payload[10];
extern const guint8 goodix5e0a_down_s12[35];
extern const guint8 goodix5e0a_up_u01[35];
