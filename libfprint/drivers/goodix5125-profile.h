/*
 * Goodix 27c6:5125 (APP12509) — static profile data.
 *
 * Geometry descriptor, CONFIG90 type-12 template, FDT constants,
 * chip/profile ids and PSK policy. Kept separate from goodix5125.c
 * so the unit test can link the profile data without pulling in the
 * GObject driver.
 *
 * UNVALIDATED ON HARDWARE: no 5125 device or capture exists in
 * this tree. All facts are carried over from
 * sorguido/goodix-27c6-5125 (main, libfprint-driver/): FpImageDevice,
 * 80x64 canonical raster, endpoints 0x81/0x01, chip ids 0x2503/0x2504,
 * 12 Chicago stages (21 in the SIGFM/NBIS fallback path), TLS PSK
 * derived at pairing (see goodix5125.c). The upstream source claims
 * ONLY 27c6:5125 (goodix_usb_id_table has a single entry; 5135 is
 * mentioned only in a credit line), so this driver claims 5125 only.
 * Opt-in only.
 *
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

/* Canonical APP12509 image contract (goodix_image_decoder.h /
 * goodix_u16_to_fpimage.h): 80 wide x 64 high, 5120 u16 samples.
 * The wire raster is transposed: wire_row runs over the image
 * height (64 rows) and each row carries width (80) pixels. */
#define GOODIX5125_WIDTH        80
#define GOODIX5125_HEIGHT       64
#define GOODIX5125_FRAME_SIZE   (GOODIX5125_WIDTH * GOODIX5125_HEIGHT)
/* Wire plaintext: 3-byte header (control + LE length) + 1 status byte
 * + 5 header bytes + 7680 packed bytes + 4-byte CRC trailer, framed
 * by the A0 outer header (4 bytes) and inner checksum (1 byte).
 * GOODIX_IMAGE_PLAINTEXT_LENGTH in the upstream decoder. */
#define GOODIX5125_PLAINTEXT_LENGTH 7693u
#define GOODIX5125_PACKED_LENGTH    7680u
#define GOODIX5125_HEADER_BYTES     8u  /* 3-byte header + 1 status + 4? see below */
#define GOODIX5125_TRAILER_BYTES    4u  /* CRC-32/MPEG-2 trailer */

#define GOODIX5125_PSK_LEN      32
/* Validator / preset-PSK TLV type (goodix_live_preflight.c:
 * BB010002 probe, BB020003 validator). The PSK itself is NOT a
 * built-in constant: it is generated at pairing and stored host-side
 * (goodix_pairing_provision / goodix_self_state, 32 bytes); the
 * device only ever holds its hash in the bb020003 TLV. */
#define GOODIX5125_PSK_FLAGS    0xbb020003u
#define GOODIX5125_BB010002_TYPE 0xbb010002u
#define GOODIX5125_BB010002_LENGTH 332u
#define GOODIX5125_BB010002_DPAPI_BLOB_LENGTH 324u
#define GOODIX5125_CONFIG90_LENGTH 224u
#define GOODIX5125_OTP_LENGTH     64u
/* CONFIG90 (0x90) derivation is OTP-driven (goodix_config90.c);
 * there is no fixed config blob. Chip ids accepted by the upstream
 * type-12 derivation. */
#define GOODIX5125_CHIP_ID_2503  0x2503u
#define GOODIX5125_CHIP_ID_2504  0x2504u
#define GOODIX5125_INTERFACE     0
#define GOODIX5125_EP_IN         0x81
#define GOODIX5125_EP_OUT        0x01
#define GOODIX5125_USB_TIMEOUT_MS 3000
#define GOODIX5125_MAX_TRANSFER   32768
/* The upstream 5125 source uses no reset-number reply (the 0xa2
 * reset there is a plain {0x01, 0x14} command; reset-number checks
 * belong to the 511/55x4 family). Kept as 0 = "no reset-number check". */
#define GOODIX5125_RESET_NUMBER   0u
/* No firmware string is pinned by the 5125 source (0xa8 is a
 * preflight discovery probe, not a version gate). */
#define GOODIX5125_FIRMWARE_VERSION ""
/* FDT: 6 channels, 12 raw bytes, touch mask 0x003f (goodix_fdt_irq_policy.h). */
#define GOODIX5125_FDT_CHANNEL_COUNT 6u
#define GOODIX5125_FDT_RAW_LENGTH    12u
#define GOODIX5125_FDT_TOUCH_MASK    0x003fu
/* Enroll stages: ChicagoHS native matcher = 12; the SIGFM/NBIS
 * fallback path uses 21 (GOODIX_SIGFM_ENROLL_REQUIRED_STAGES). */
#define GOODIX5125_ENROLL_STAGES_CHICAGO 12u
#define GOODIX5125_ENROLL_STAGES_SIGFM   21u
#define GOODIX5125_ENROLL_STAGES GOODIX5125_ENROLL_STAGES_SIGFM
#define GOODIX5125_SCAN_TYPE     FP_SCAN_TYPE_PRESS
/* PPMM is not established by the upstream source (physical scan
 * resolution unresolved); SIGFM/NBIS both work without it. */
#define GOODIX5125_PPMM_UNKNOWN  0.0

extern const GoodixTlsImageGeometry GOODIX5125_GEOMETRY;
/* CONFIG90 type-12 template (224 bytes, verbatim from
 * goodix_config90.c). Patched from OTP by the driver-local
 * goodix5125_derive_config90() in goodix5125.c. */
extern const guint8 goodix5125_config90_template[GOODIX5125_CONFIG90_LENGTH];

/* OTP-derived CONFIG90 (driver-local port of upstream
 * goodix_config90.c). Returns FALSE when the OTP CRCs / calibration
 * are invalid or the chip id is not 0x2503/0x2504. */
gboolean goodix5125_derive_config90 (guint16   chip_id,
                                      const guint8 *otp,
                                      gsize      otp_length,
                                      guint8     output[GOODIX5125_CONFIG90_LENGTH]);
/* No PSK bytes here by design (see PSK policy above). */
