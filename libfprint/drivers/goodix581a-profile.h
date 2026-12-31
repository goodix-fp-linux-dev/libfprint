/*
 * Goodix 27c6:581a (Xiaomi GM168) — static profile data.
 *
 * Geometry descriptor, FDT/mode payloads, config blob, PSK candidate
 * keys and OTP calibration decoding. Kept separate from goodix581a.c so
 * the unit test can link the profile data without pulling in the GObject
 * driver.
 *
 * UNVALIDATED ON HARDWARE: ported from the community goodixtls581a
 * driver (PR #48, 27c6:581a) onto the shared goodix-tls-* cores; all
 * constants are carried over unmodified. Opt-in only.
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

#define GOODIX581A_WIDTH        80
#define GOODIX581A_HEIGHT       64
#define GOODIX581A_FRAME_SIZE   (GOODIX581A_WIDTH * GOODIX581A_HEIGHT)
#define GOODIX581A_PACKED_FRAME_SIZE (GOODIX581A_HEIGHT * 120) /* 7680 */
#define GOODIX581A_RAW_FRAME_SIZE (GOODIX581A_PACKED_FRAME_SIZE + 4) /* 7684 */

#define GOODIX581A_PSK_LEN     32
#define GOODIX581A_CONFIG_LEN  256
/* GM168SEC preset-PSK tag: SHA256(PSK) under tag 0xbb020001. */
#define GOODIX581A_PSK_TAG     0xbb020001u
#define GOODIX581A_PSK_FLAGS   0xbb020001u

typedef enum {
  GOODIX581A_OTP_DAC_NONE = 0,
  GOODIX581A_OTP_DAC_FT,
  GOODIX581A_OTP_DAC_MT,
  GOODIX581A_OTP_DAC_FALLBACK,
} Goodix581aOtpDacSource;

typedef struct
{
  gboolean               ft_info_valid;
  gboolean               ft_dac_valid;
  gboolean               mt_info_valid;
  gboolean               mt_dac_valid;
  Goodix581aOtpDacSource dac_source;
  guint8                 dac[4];
  gboolean               has_tcode_diff;
  guint16                tcode;
  guint16                diff;
  gboolean               has_fdt_offset;
  guint8                 fdt_offset;
} Goodix581aOtpCalib;

extern const GoodixTlsImageGeometry GOODIX581A_GEOMETRY;

/* Unpack a 7680-byte packed frame (plus optional 4-byte footer handled
 * by the caller) into physical row-major 80x64 order. The core unpacker
 * produces a 64-wide intermediate; this reindexes it to 80-wide. */
gboolean goodix581a_unpack_frame (const guint8 *packed,
                                   gsize         packed_len,
                                   guint16      *image,
                                   GError      **error);
extern const guint8 goodix581a_config[GOODIX581A_CONFIG_LEN];
extern const guint8 goodix581a_fdt_down[35];
extern const guint8 goodix581a_fdt_up[35];
extern const guint8 goodix581a_get_image_mode1[10];
extern const guint8 goodix581a_get_image_mode5[10];
extern const guint8 goodix581a_payload_36[35];

/* PSK candidates the GM168 digest (SHA256(PSK)) is matched against. */
typedef struct
{
  const gchar  *name;
  const guint8 *key;
  guint16       length;
} Goodix581aPskCandidate;

extern const Goodix581aPskCandidate goodix581a_psk_candidates[];
extern const guint goodix581a_psk_candidate_count;

guint8 goodix581a_otp_crc8 (const guint8 *data, gsize length);

void goodix581a_decode_otp (const guint8        otp[64],
                            Goodix581aOtpCalib *calib);

void goodix581a_apply_otp_to_payloads (const Goodix581aOtpCalib *calib,
                                        guint8                   *mcu_config,
                                        gsize                     mcu_config_len,
                                        guint8                   *fdt_down,
                                        gsize                     fdt_down_len,
                                        guint8                   *fdt_up,
                                        gsize                     fdt_up_len,
                                        guint8                   *get_image_mode1,
                                        gsize                     get_image_mode1_len,
                                        guint8                   *get_image_mode5,
                                        gsize                     get_image_mode5_len,
                                        guint8                   *payload_36,
                                        gsize                     payload_36_len);
