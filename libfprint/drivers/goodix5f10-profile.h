/*
 * Goodix 27c6:5f10 (GF3206 "MilanG") - static profile data.
 *
 * Geometry descriptor, FDT payloads, MCU config blob and the preset
 * PSK reference, carried over unmodified from PR #36
 * (gilberg-vrn/libfprint:goodix5f10-sigfm, goodix5f10.{c,h}).
 * Kept separate from goodix5f10.c so the unit test can link the
 * profile data without pulling in the GObject driver.
 *
 * UNVALIDATED ON HARDWARE: no 5f10 device or capture exists in this
 * tree. The TLS PSK is the all-zero key (the original TLS server
 * zeroed it); goodix_5f10_psk_0 is the preset-PSK reference the
 * device is expected to hold (provisioned out-of-band), checked on
 * activation. Opt-in only.
 *
 * Copyright (C) 2021 Alexander Meiler, Matthieu CHARETTE, Natasha England-Elbro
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

/* Output image: 176 wide x 54 high (transposed from the wire). */
#define GOODIX5F10_WIDTH        176
#define GOODIX5F10_HEIGHT       54
#define GOODIX5F10_FRAME_SIZE   (GOODIX5F10_WIDTH * GOODIX5F10_HEIGHT)
#define GOODIX5F10_ROW_STRIDE   84  /* raw bytes per scan row */
#define GOODIX5F10_ROW_PIXELS   54  /* decoded pixels per scan row */
#define GOODIX5F10_HEADER_BYTES 8
/* Header + 176 rows of 84 bytes; the wire frame adds a 4-byte trailer. */
#define GOODIX5F10_PACKED_SIZE  (GOODIX5F10_HEADER_BYTES + GOODIX5F10_ROW_STRIDE * GOODIX5F10_WIDTH)
#define GOODIX5F10_RAW_FRAME_SIZE (GOODIX5F10_PACKED_SIZE + 4)

#define GOODIX5F10_PSK_LEN      32
#define GOODIX5F10_CONFIG_LEN   224
#define GOODIX5F10_RESET_NUMBER 1024
#define GOODIX5F10_PSK_FLAGS    0xbb020003u
#define GOODIX5F10_FIRMWARE_VERSION "GF_ST411SEC_APP_"
#define GOODIX5F10_INTERFACE    0
#define GOODIX5F10_EP_IN        0x81
#define GOODIX5F10_EP_OUT       0x01

extern const GoodixTlsImageGeometry GOODIX5F10_GEOMETRY;
extern const guint8 goodix5f10_psk_0[GOODIX5F10_PSK_LEN];
extern const guint8 goodix5f10_config[GOODIX5F10_CONFIG_LEN];
/* FDT templates, verbatim from the original. fdt_mode is sent
 * verbatim (leading 0x0d selector included) to 0x36; fdt_down /
 * fdt_up templates are sent to 0x32 / 0x34 with 0x0c / 0x0e
 * prepended, as in the original send helpers. */
extern const guint8 goodix5f10_fdt_mode[22];
extern const guint8 goodix5f10_fdt_down[21];
extern const guint8 goodix5f10_fdt_up[21];
