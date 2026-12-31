/*
 * Goodix 27c6:5395 / 27c6:5335 / 27c6:5385 (53x5 series) driver.
 *
 * Port of PR #35 (goodix-fp-dump reference) onto the shared cores
 * where they genuinely apply: 12-bit image unpack via
 * goodix-tls-image and the 0xa5a5 config checksum via
 * goodix-tls-config. The 64-byte-chunk framing, GTLS/MCU handshake
 * and GEA/AES image decryption stay device-local
 * (goodix53x5_proto.{c,h}) — they share nothing with the 0xA0/TLS
 * cores. AES uses OpenSSL (no NSS in this tree). Opt-in only.
 *
 * UNVALIDATED ON HARDWARE: no device or capture exists; behaviour
 * is pinned by tests/test-goodix53x5.c golden tests only.
 *
 * Goodix 53x5 series driver for libfprint
 * Copyright (C) 2024 libfprint contributors
 *
 * Based on the reference Python implementation by goodix-fp-dump contributors
 * https://github.com/goodix-fp-linux-dev/goodix-fp-dump
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#pragma once

#include "drivers_api.h"
#include "goodix53x5-profile.h"
#include "goodix53x5_proto.h"

G_DECLARE_FINAL_TYPE (FpiDeviceGoodix53x5, fpi_device_goodix53x5,
                      FPI, DEVICE_GOODIX53X5, FpImageDevice)


/*
 * Init SSM states — run once on img_open:
 *  ping → read firmware version → soft reset → read chip ID →
 *  read OTP → verify/write PSK → GTLS handshake → upload config →
 *  calibration (FDT+images) → sleep → done
 */
typedef enum {
  INIT_PING = 0,
  INIT_PING_RECV,                  /* dead — ACK consumed by send_cb */
  INIT_FW_VERSION,
  INIT_FW_VERSION_RECV,            /* posts recv for real reply */
  INIT_FW_VERSION_PARSE,           /* parses firmware version string */
  INIT_RESET,
  INIT_RESET_RECV,                 /* dead — ACK consumed by send_cb */
  INIT_READ_CHIP_ID,
  INIT_READ_CHIP_ID_RECV,          /* posts recv for real reply */
  INIT_READ_CHIP_ID_PARSE,         /* logs chip ID */
  INIT_READ_OTP,
  INIT_READ_OTP_RECV,              /* posts recv for real reply */
  INIT_READ_OTP_PARSE,             /* parses OTP calibration data */
  INIT_READ_PSK_HASH,
  INIT_READ_PSK_HASH_RECV,         /* posts recv for prod-read reply */
  INIT_READ_PSK_HASH_PARSE,        /* validates hash, sets need_psk_write */
  INIT_WRITE_PSK,                  /* only entered if PSK hash mismatch */
  INIT_WRITE_PSK_RECV,             /* posts recv for prod-write reply */
  INIT_WRITE_PSK_PARSE,            /* validates write result */
  INIT_GTLS_CLIENT_HELLO,
  INIT_GTLS_CLIENT_HELLO_RECV,     /* dead — ACK consumed by send_cb */
  INIT_GTLS_SERVER_IDENTITY_RECV,  /* posts recv for server identity push */
  INIT_GTLS_SERVER_IDENTITY_PARSE, /* derives session key + verifies identity */
  INIT_GTLS_CLIENT_IDENTITY,
  INIT_GTLS_CLIENT_IDENTITY_RECV,  /* dead — ACK consumed by send_cb */
  INIT_GTLS_SERVER_DONE_RECV,      /* posts recv for server-done push */
  INIT_GTLS_SERVER_DONE_PARSE,     /* verifies handshake result */
  INIT_UPLOAD_CONFIG,
  INIT_UPLOAD_CONFIG_RECV,         /* posts recv for config reply */
  INIT_UPLOAD_CONFIG_PARSE,        /* validates config result */
  INIT_CALIB_FDT_DOWN_TX_ON,
  INIT_CALIB_FDT_DOWN_TX_ON_RECV,  /* posts recv */
  INIT_CALIB_FDT_DOWN_TX_ON_PARSE, /* extracts FDT base data */
  INIT_CALIB_IMG_TX_ON,
  INIT_CALIB_IMG_TX_ON_RECV,       /* posts recv */
  INIT_CALIB_IMG_TX_ON_PARSE,      /* discards calibration image */
  INIT_CALIB_FDT_DOWN_TX_OFF,
  INIT_CALIB_FDT_DOWN_TX_OFF_RECV, /* posts recv */
  INIT_CALIB_FDT_DOWN_TX_OFF_PARSE,/* validates FDT bases */
  INIT_CALIB_IMG_TX_OFF,
  INIT_CALIB_IMG_TX_OFF_RECV,      /* posts recv */
  INIT_CALIB_IMG_TX_OFF_PARSE,     /* discards calibration image */
  INIT_CALIB_FDT_DOWN_TX_ON_2,
  INIT_CALIB_FDT_DOWN_TX_ON_2_RECV,  /* posts recv */
  INIT_CALIB_FDT_DOWN_TX_ON_2_PARSE, /* discards second FDT event */
  INIT_SLEEP,
  INIT_SLEEP_RECV,                 /* dead — ACK consumed by send_cb */
  INIT_NUM_STATES,
} FpiDeviceGoodix53x5InitState;

/*
 * Capture SSM states — run for each finger-down / finger-up cycle:
 *  EC on → FDT down → wait FDT event → read image → FDT up →
 *  wait FDT up event → sleep → EC off → report
 */
typedef enum {
  CAPTURE_EC_ON = 0,
  CAPTURE_EC_ON_RECV,           /* posts recv for real EC-on reply */
  CAPTURE_EC_ON_PARSE,          /* verifies EC-on reply */
  CAPTURE_FDT_DOWN,
  CAPTURE_FDT_DOWN_RECV,        /* dead — ACK consumed by send_cb */
  CAPTURE_WAIT_FINGER_DOWN,     /* posts recv for FDT down event */
  CAPTURE_WAIT_FINGER_DOWN_PARSE,/* processes FDT event, reports finger on */
  CAPTURE_MANUAL_FDT,
  CAPTURE_MANUAL_FDT_RECV,      /* posts recv for manual FDT reply */
  CAPTURE_MANUAL_FDT_PARSE,     /* discards manual FDT reply */
  CAPTURE_GET_IMAGE,
  CAPTURE_GET_IMAGE_RECV,       /* posts recv for image reply */
  CAPTURE_GET_IMAGE_PARSE,      /* decrypts + decodes + reports image */
  CAPTURE_FDT_UP,
  CAPTURE_FDT_UP_RECV,          /* dead — ACK consumed by send_cb */
  CAPTURE_WAIT_FINGER_UP,       /* posts recv for FDT up event */
  CAPTURE_WAIT_FINGER_UP_PARSE, /* processes FDT up event, reports finger off */
  CAPTURE_SLEEP,
  CAPTURE_SLEEP_RECV,           /* dead — ACK consumed by send_cb */
  CAPTURE_EC_OFF,
  CAPTURE_EC_OFF_RECV,          /* posts recv for real EC-off reply */
  CAPTURE_EC_OFF_PARSE,         /* verifies EC-off reply */
  CAPTURE_NUM_STATES,
} FpiDeviceGoodix53x5CaptureState;

/*
 * Per-device instance data
 */
struct _FpiDeviceGoodix53x5
{
  FpImageDevice parent;

  /* USB endpoints (discovered during open) */
  guint8 ep_in;
  guint8 ep_out;

  /* Current running SSM */
  FpiSsm *ssm;

  /* Receive buffer — large enough for the biggest message we expect
   * (encrypted image: ~0x5000+ bytes in many chunks) */
  GByteArray *recv_buf;

  /* Calibration data derived from OTP */
  Goodix53x5CalibParams calib;

  /* GTLS context — valid after handshake */
  Goodix53x5GTLSCtx gtls;

  /* Deactivation requested flag */
  gboolean deactivating;

  /* PSK hash mismatch: need to write white-box PSK */
  gboolean need_psk_write;

};
