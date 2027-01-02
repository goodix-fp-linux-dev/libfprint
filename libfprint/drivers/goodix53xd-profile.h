/*
 * Goodix 27c6:538d (GF5298) and 27c6:521d (GFUSB_GM168SEC) - static profile data.
 *
 * Geometry, config blobs, PSK constants and FDT payloads, copied verbatim
 * from lbssousa/libfprint branch goodix-538d-sigfm-gtls
 * (libfprint/drivers/goodixtls/goodix53xd.h, goodix52xd.h). Kept separate
 * from goodix53xd.c so the unit test can link the profile data without
 * pulling in the GObject driver.
 *
 * Both PIDs share one geometry (64x80, 6 bytes per 4 pixels, no header or
 * trailer on the 0x20 payload), the same PSK flags and the same vendor
 * default PSK (SHA-256 of the all-zero TLS PSK). They differ only in
 * firmware string and in two config bytes (positions 175 and 235) plus the
 * resulting config checksum.
 *
 * UNVALIDATED ON HARDWARE: no 538d or 521d hardware is available; all
 * tests are synthetic.
 */

#pragma once

#include <glib.h>

#include "goodix-tls-image.h"

#define GOODIX53XD_WIDTH        64
#define GOODIX53XD_HEIGHT       80
#define GOODIX53XD_SCAN_WIDTH   64
#define GOODIX53XD_SCAN_HEIGHT  80
#define GOODIX53XD_FRAME_SIZE   (GOODIX53XD_WIDTH * GOODIX53XD_HEIGHT)
#define GOODIX53XD_RAW_FRAME_SIZE (GOODIX53XD_SCAN_HEIGHT * GOODIX53XD_SCAN_WIDTH) / 4 * 6

/* The 0x20 image payload is the packed frame itself: no header, no
 * trailer (the original decode_frame() consumed RAW_FRAME_SIZE bytes
 * directly). */
#define GOODIX53XD_PACKED_SIZE GOODIX53XD_RAW_FRAME_SIZE

#define GOODIX53XD_PSK_LEN      32
#define GOODIX53XD_CONFIG_LEN   256
#define GOODIX53XD_RESET_NUMBER 2048
#define GOODIX53XD_PSK_FLAGS    0xbb020001u
#define GOODIX53XD_FIRMWARE_VERSION "GF5298_GM168SEC_APP_13016"
#define GOODIX53XD_INTERFACE   0
#define GOODIX53XD_EP_IN       (0x83 | 0x80)
#define GOODIX53XD_EP_OUT      (0x01 | 0x00)

#define GOODIX52XD_WIDTH        64
#define GOODIX52XD_HEIGHT       80
#define GOODIX52XD_SCAN_WIDTH   64
#define GOODIX52XD_SCAN_HEIGHT  80
#define GOODIX52XD_FRAME_SIZE   (GOODIX52XD_WIDTH * GOODIX52XD_HEIGHT)
#define GOODIX52XD_RAW_FRAME_SIZE (GOODIX52XD_SCAN_HEIGHT * GOODIX52XD_SCAN_WIDTH) / 4 * 6
#define GOODIX52XD_PACKED_SIZE GOODIX52XD_RAW_FRAME_SIZE
#define GOODIX52XD_CONFIG_LEN   256
#define GOODIX52XD_RESET_NUMBER 2048
#define GOODIX52XD_PSK_FLAGS    0xbb020001u
#define GOODIX52XD_FIRMWARE_VERSION "GFUSB_GM168SEC_APP_10019"
#define GOODIX52XD_INTERFACE   0
#define GOODIX52XD_EP_IN       (0x83 | 0x80)
#define GOODIX52XD_EP_OUT      (0x01 | 0x00)

/* Per-PID selection, used as driver_data in the id_table. */
#define GOODIX53XD_PROFILE_538D 0
#define GOODIX53XD_PROFILE_521D  1

/* SIGFM enrollment / matching tuning, from goodix53xd.c. */
#define GOODIX53XD_ENROLL_SAMPLES 16
#define GOODIX53XD_MIN_CAPTURE_KEYPOINTS 8
#define GOODIX53XD_FINGER_MIN_KEYPOINTS 5
#define GOODIX53XD_FINGER_POLL_MS 80
#define GOODIX53XD_ENROLL_DUPLICATE_SCORE 5000
#define GOODIX53XD_SIGFM_BEST_MIN 24
#define GOODIX53XD_CALIB_MAX_SESSIONS 16
#define GOODIX53XD_BZ3_THRESHOLD 24

/* 521d (original goodix52xd.c) captured 10 frames per swipe and
 * assembled them; 538d captures one frame per press. */
#define GOODIX52XD_CAP_FRAMES 10

extern const GoodixTlsImageGeometry GOODIX53XD_GEOMETRY;
extern const GoodixTlsImageGeometry GOODIX52XD_GEOMETRY;
extern const guint8 goodix53xd_psk_0[GOODIX53XD_PSK_LEN];
extern const guint8 goodix53xd_config[GOODIX53XD_CONFIG_LEN];
extern const guint8 goodix52xd_config[GOODIX52XD_CONFIG_LEN];
extern const guint8 goodix53xd_fdt_mode[27];
extern const guint8 goodix52xd_fdt_mode[27];
extern const guint8 goodix52xd_fdt_down[39];
