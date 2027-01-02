/*
 * Goodix 27c6:5503 — static profile data.
 *
 * Geometry descriptor, config blob, PSK reference hash and FDT payloads.
 * Kept separate from goodix5503.c so the unit test can link the profile
 * data without pulling in the GObject driver.
 *
 * Values taken from goodix-fp-dump driver_5503.py, verified on firmware
 * GF3208_RTSEC_APP_10062 / IAP MILAN_RTSEC_IAP_10027 (see the original
 * goodixtls/goodix5503.h). UNVALIDATED on hardware in this tree:
 * ported from the community driver, opt-in only.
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

#define GOODIX5503_WIDTH        64
#define GOODIX5503_HEIGHT       80
#define GOODIX5503_FRAME_SIZE   (GOODIX5503_WIDTH * GOODIX5503_HEIGHT)
/* Wire image: 64 pixels per row in 6-byte/4-pixel groups (96 bytes),
 * no frame header, 4-byte trailer. The original decode_checked()
 * decodes linearly from byte 0 with frame_header=0, frame_trailer=4. */
#define GOODIX5503_ROW_BYTES    ((GOODIX5503_WIDTH / 4) * 6)
#define GOODIX5503_FRAME_HEADER 0
#define GOODIX5503_FRAME_TRAILER 4
#define GOODIX5503_PACKED_FRAME_SIZE \
  (GOODIX5503_FRAME_HEADER + GOODIX5503_HEIGHT * GOODIX5503_ROW_BYTES)
#define GOODIX5503_PLAINTEXT_SIZE \
  (GOODIX5503_PACKED_FRAME_SIZE + GOODIX5503_FRAME_TRAILER)

#define GOODIX5503_PSK_LEN     32
#define GOODIX5503_CONFIG_LEN  256
#define GOODIX5503_PSK_FLAGS   0xbb020007u
#define GOODIX5503_FDT_MODE_LEN  22
#define GOODIX5503_FDT_DOWN_LEN  21
#define GOODIX5503_FDT_UP_LEN    21
#define GOODIX5503_GET_IMAGE_LEN 10

extern const GoodixTlsImageGeometry GOODIX5503_GEOMETRY;
extern const guint8 goodix5503_pmk_hash[GOODIX5503_PSK_LEN];
extern const guint8 goodix5503_config[GOODIX5503_CONFIG_LEN];
/* MCU_SWITCH_TO_FDT_MODE payload, sent as-is (22 bytes). */
extern const guint8 goodix5503_fdt_mode[GOODIX5503_FDT_MODE_LEN];
/* MCU_SWITCH_TO_FDT_DOWN / FDT_UP payloads without the leading
 * 0x0c / 0x0e (added by the driver, as in the original). */
extern const guint8 goodix5503_fdt_down[GOODIX5503_FDT_DOWN_LEN];
extern const guint8 goodix5503_fdt_up[GOODIX5503_FDT_UP_LEN];
/* MCU_GET_IMAGE payload (10 bytes). */
extern const guint8 goodix5503_get_image[GOODIX5503_GET_IMAGE_LEN];
