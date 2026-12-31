/*
 * Goodix 27c6:5395 / 27c6:5335 / 27c6:5385 (53x5 family) — static profile data.
 *
 * Sensor geometry, 256-byte default config, OTP CRC-8 table and the
 * zero-PSK white-box blob / PSK hash. Kept separate from goodix53x5.c so
 * the unit test can link the profile data without pulling in the GObject
 * driver.
 *
 * The 53x5 wire framing (64-byte chunks, 0xAA checksum, category/command
 * byte) and the GTLS/MCU handshake are distinct from the shared
 * goodix-tls-* cores and stay in goodix53x5_proto.{c,h}; only the
 * 12-bit unpack (byte-identical to goodix_tls_image_unpack_group) and
 * the 0xa5a5 config checksum (goodix-tls-config) are shared.
 *
 * UNVALIDATED ON HARDWARE: ported from PR #35 (goodix-fp-dump reference)
 * without a device or capture. Opt-in only.
 *
 * Copyright (C) 2024 libfprint contributors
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

#define GOODIX53X5_USB_CHUNK_SIZE 0x40         /* 64 bytes per USB bulk chunk */

#define GOODIX53X5_SENSOR_WIDTH 108
#define GOODIX53X5_SENSOR_HEIGHT 88
#define GOODIX53X5_SENSOR_PIXELS (GOODIX53X5_SENSOR_WIDTH * GOODIX53X5_SENSOR_HEIGHT)

/* Upscale factor applied before passing image to MINDTCT minutiae detector. */
#define GOODIX53X5_ENLARGE_FACTOR 2

#define GOODIX53X5_FDT_BASE_LEN 24

#define GOODIX53X5_GTLS_SESSION_KEY_LEN 0x44   /* 68 bytes */
#define GOODIX53X5_SYMMETRIC_KEY_LEN 16
#define GOODIX53X5_SYMMETRIC_IV_LEN 16
#define GOODIX53X5_HMAC_KEY_LEN 32
#define GOODIX53X5_RANDOM_LEN 32
#define GOODIX53X5_IDENTITY_LEN 32
#define GOODIX53X5_PSK_LEN 32
#define GOODIX53X5_PSK_WHITE_BOX_LEN 96

#define GOODIX53X5_IMAGE_DATA_TYPE 0xAA01u

#define GOODIX53X5_ENCRYPT_BLOCKS 15
#define GOODIX53X5_GEA_BLOCK_SIZE 0x3F0
#define GOODIX53X5_GEA_FIRST_BLOCK_SIZE 0x3A7
#define GOODIX53X5_AES_BLOCK_SIZE 0x3F0

#define GOODIX53X5_MCU_CLIENT_HELLO 0xFF01u
#define GOODIX53X5_MCU_SERVER_IDENTITY 0xFF02u
#define GOODIX53X5_MCU_CLIENT_IDENTITY 0xFF03u
#define GOODIX53X5_MCU_SERVER_DONE 0xFF04u

#define GOODIX53X5_PROD_SEALED_PSK 0xB001u
#define GOODIX53X5_PROD_PSK_WHITE_BOX 0xB002u
#define GOODIX53X5_PROD_PSK_HASH 0xB003u

#define GOODIX53X5_CAT_IMAGE 0x2
#define GOODIX53X5_CAT_FDT 0x3
#define GOODIX53X5_CAT_SLEEP 0x6
#define GOODIX53X5_CAT_READ_REG 0x8
#define GOODIX53X5_CAT_CONFIG 0x9
#define GOODIX53X5_CAT_RESET 0xA
#define GOODIX53X5_CAT_ACK 0xB
#define GOODIX53X5_CAT_MCU 0xD
#define GOODIX53X5_CAT_PRODUCTION 0xE

#define GOODIX53X5_CMD_IMAGE_GET 0x0
#define GOODIX53X5_CMD_FDT_DOWN 0x1
#define GOODIX53X5_CMD_FDT_UP 0x2
#define GOODIX53X5_CMD_FDT_MANUAL 0x3
#define GOODIX53X5_CMD_SLEEP 0x0
#define GOODIX53X5_CMD_READ_REG 0x1
#define GOODIX53X5_CMD_CONFIG_UPLOAD 0x0
#define GOODIX53X5_CMD_RESET 0x1
#define GOODIX53X5_CMD_READ_OTP 0x3
#define GOODIX53X5_CMD_FW_VERSION 0x4
#define GOODIX53X5_CMD_EC_CONTROL 0x7
#define GOODIX53X5_CMD_MCU 0x1
#define GOODIX53X5_CMD_PROD_WRITE 0x1
#define GOODIX53X5_CMD_PROD_READ 0x2

#define GOODIX53X5_FDT_DOWN_OPCODE 0x0C
#define GOODIX53X5_FDT_UP_OPCODE 0x0E
#define GOODIX53X5_FDT_MANUAL_TX_ON 0x0D
#define GOODIX53X5_FDT_MANUAL_TX_OFF 0x8D

#define GOODIX53X5_IMG_TX_ENABLE 0x01
#define GOODIX53X5_IMG_TX_DISABLE 0x81
#define GOODIX53X5_IMG_FINGER_FLAG 0x40
#define GOODIX53X5_IMG_HV_VALUE 0x06
#define GOODIX53X5_IMG_HV_DISABLED 0x10

#define GOODIX53X5_CFG_TCODE_TAG 0x005Cu
#define GOODIX53X5_CFG_DAC_L_TAG 0x0220u
#define GOODIX53X5_CFG_DELTA_DOWN_TAG 0x0082u

extern const GoodixTlsImageGeometry GOODIX53X5_GEOMETRY;
extern const guint8 goodix53x5_default_config[256];
extern const guint8 goodix53x5_otp_hash_table[256];

/* PSK white-box blob (96 bytes): all-zero 32-byte PSK in white-box format. */
#define GOODIX53X5_PSK_WHITE_BOX \
        "\xec\x35\xae\x3a\xbb\x45\xed\x3f\x12\xc4\x75\x1f\x1e\x5c\x2c\xc0" \
        "\x5b\x3c\x54\x52\xe9\x10\x4d\x9f\x2a\x31\x18\x64\x4f\x37\xa0\x4b" \
        "\x6f\xd6\x6b\x1d\x97\xcf\x80\xf1\x34\x5f\x76\xc8\x4f\x03\xff\x30" \
        "\xbb\x51\xbf\x30\x8f\x2a\x98\x75\xc4\x1e\x65\x92\xcd\x2a\x2f\x9e" \
        "\x60\x80\x9b\x17\xb5\x31\x60\x37\xb6\x9b\xb2\xfa\x5d\x4c\x8a\xc3" \
        "\x1e\xdb\x33\x94\x04\x6e\xc0\x6b\xbd\xac\xc5\x7d\xa6\xa7\x56\xc5"

/* SHA-256 of the all-zero 32-byte PSK. */
#define GOODIX53X5_PSK_HASH \
        "\x66\x68\x7a\xad\xf8\x62\xbd\x77\x6c\x8f\xc1\x8b\x8e\x9f\x8e\x20" \
        "\x08\x97\x14\x85\x6e\xe2\x33\xb3\x90\x2a\x59\x1d\x0d\x5f\x29\x25"
