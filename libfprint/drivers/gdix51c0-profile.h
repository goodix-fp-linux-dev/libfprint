/*
 * Goodix GDIX51C0 (ACPI GDIX51C0, SPI via spidev) — static profile data.
 *
 * Geometry descriptor, SPI / wire constants, command ids, PSK policy and
 * the packed-12-bit decoder. No GObject: linked into the unit test
 * directly.
 *
 * Transport: SPI through a spidev node (discovery:
 * FPI_DEVICE_UDEV_SUBTYPE_SPIDEV + spi_acpi_id "GDIX51C0", matched by
 * fp-context against the spidev sysfs path). This is NOT a chardev:
 * the upstream driver opens the spidev node itself and speaks SPI
 * directly (SPI_IOC_MESSAGE full-duplex reads, header+payload as two
 * separate CS cycles on writes). GPIO reset/IRQ are separate lines
 * (libgpiod upstream; sysfs fallback in gdix51c0.c here).
 *
 * Sensor: chip id 0x2504, sensor type 12 (ChicagoHS), 64-byte OTP,
 * 80x64 readout. Packed stream: 5120 12-bit samples in 7680 bytes
 * (6 bytes = 4 samples), fast axis 64, slow axis 80. The Chicago
 * regroup maps stream index n to image[(n % 64) * 80 + n / 64], i.e.
 * the canonical 80-wide x 64-high raster.
 *
 * TLS: host is TLS 1.2 PSK server, cipher PSK-AES128-GCM-SHA256,
 * identity "Client_identity", 32-byte PSK. NOTE: the shared
 * goodix-tls-session core historically pinned the CBC suite; the
 * driver uses goodix_tls_session_new_with_cipher() with the GCM
 * suite. PSK is per-device (provisioned into the MCU white-box
 * register 0xbb010003, host copy root-owned 0600 at
 * /var/lib/fprint/gdix51c0.psk, GOODIX_TLS_PSK_HEX env override).
 * No PSK bytes are baked in. White-box provisioning / stale-key
 * repair are NOT ported (see gdix51c0.c header).
 *
 * Matching: native Chicago type-24 matcher NOT ported. Fallback is
 * SIGFM (HAVE_SIGFM) else NBIS, with 12 enroll stages (the native
 * Chicago policy; SIGFM/NBIS normally want more, but 12 is the
 * upstream-accepted stage count and the fallback is UNVALIDATED).
 *
 * UNVALIDATED ON HARDWARE: no GDIX51C0 device or capture exists in
 * this tree. Opt-in only (-Ddrivers=...,gdix51c0).
 *
 * Copyright (C) 2026 (port)
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#pragma once

#include <glib.h>

#include "fp-device.h"
#include "goodix-tls-image.h"

#define GDIX51C0_ACPI_ID "GDIX51C0"
#define GDIX51C0_CHIP_ID 0x2504u
#define GDIX51C0_SENSOR_TYPE 12u
#define GDIX51C0_OTP_LENGTH 64u

/* Readout axes: 64-sample fast axis, 80-sample slow axis. */
#define GDIX51C0_SENSOR_WIDTH 64u
#define GDIX51C0_SENSOR_HEIGHT 80u
/* Canonical image: 80 columns x 64 rows (transpose of readout axes). */
#define GDIX51C0_WIDTH 80u
#define GDIX51C0_HEIGHT 64u
#define GDIX51C0_FRAME_PIXELS (GDIX51C0_WIDTH * GDIX51C0_HEIGHT)
#define GDIX51C0_PACKED_LENGTH 7680u /* 5120 px * 1.5 bytes/px */

/* SPI settings recovered from the official transport. */
#define GDIX51C0_SPI_SPEED_HZ 10000000u /* 10 MHz */
#define GDIX51C0_SPI_MODE 0u            /* CPOL=0, CPHA=0 */
#define GDIX51C0_SPI_BITS_PER_WORD 8u
#define GDIX51C0_SPI_CHUNK 2048u        /* SPI_IOC_MESSAGE page cap */
#define GDIX51C0_RESPONSE_TIMEOUT_USEC (1 * 1000 * 1000)
#define GDIX51C0_FDT_MANUAL_TIMEOUT_USEC (10 * 1000 * 1000)

/* GPIO defaults recovered for the original test platform. Proper fix
 * is ACPI _CRS resolution; override with env vars (see gdix51c0.c). */
#define GDIX51C0_DEFAULT_GPIOCHIP "/dev/gpiochip0"
#define GDIX51C0_DEFAULT_IRQ_LINE 321u
#define GDIX51C0_DEFAULT_RESET_LINE 140u
#define GDIX51C0_ENV_GPIOCHIP "GDIX51C0_GPIOCHIP"
#define GDIX51C0_ENV_IRQ_LINE "GDIX51C0_IRQ_LINE"
#define GDIX51C0_ENV_RESET_LINE "GDIX51C0_RESET_LINE"
#define GDIX51C0_ENV_PSK_HEX "GOODIX_TLS_PSK_HEX"
#define GDIX51C0_ENV_PSK_STATE_FILE "GDIX51C0_PSK_STATE_FILE"
#define GDIX51C0_DEFAULT_PSK_STATE_FILE "/var/lib/fprint/gdix51c0.psk"

/* TLS-PSK identity and cipher (upstream gdix51c0-tls.c). */
#define GDIX51C0_PSK_LEN 32u
#define GDIX51C0_PSK_IDENTITY "Client_identity"
#define GDIX51C0_TLS_CIPHER "PSK-AES128-GCM-SHA256"

/* Outer wrapper / inner command bytes. Command byte is
 * (category << 4) | (operation << 1). */
#define GDIX51C0_PKT_WRITE 0xa0u
#define GDIX51C0_PKT_READ 0xb0u
#define GDIX51C0_CMD_NAV 0x50u
#define GDIX51C0_CMD_FDT_DOWN 0x32u
#define GDIX51C0_CMD_FDT_UP 0x34u
#define GDIX51C0_CMD_FDT_MANUAL 0x36u
#define GDIX51C0_CMD_IMAGE_T0 0x20u /* background (no finger) */
#define GDIX51C0_CMD_IMAGE_T1 0x22u /* with finger */
#define GDIX51C0_CMD_TLS_SERVER_INIT 0xd0u
#define GDIX51C0_CMD_TLS_ESTABLISHED 0xd4u
#define GDIX51C0_CHECKSUM_SEED 0xaau

/* Enroll stages: native Chicago policy (12 accepted stages). */
#define GDIX51C0_ENROLL_STAGES 12u
#define GDIX51C0_SCAN_TYPE FP_SCAN_TYPE_PRESS
#define GDIX51C0_PPMM 0.0 /* unresolved upstream; SIGFM/NBIS do not need it */

extern const GoodixTlsImageGeometry GDIX51C0_GEOMETRY;

/* Build the 4-byte outer header: type, LE16 length, header-byte sum. */
gboolean gdix51c0_build_outer_header (guint8 type, guint16 payload_len,
                                      guint8 header[4]);
/* Parse/validate a 4-byte outer header. */
gboolean gdix51c0_parse_outer_header (const guint8 header[4], guint8 *type,
                                      guint16 *payload_len);
/* Build cmd + LE16 (payload+1) + payload + checksum (packet sums to
 * 0xaa). Returns total length or -1. */
gssize gdix51c0_build_command (guint8 cmd, const guint8 *payload, gsize payload_len,
                               guint8 *out, gsize out_cap);
/* Decode a command packet: checksum must validate (0x88 null-checksum
 * accepted only when @allow_null_checksum). */
gboolean gdix51c0_decode_command (const guint8 *packet, gsize packet_len,
                                  gboolean allow_null_checksum, guint8 *cmd_out,
                                  const guint8 **payload_out,
                                  gsize *payload_len_out, gboolean *cksum_ok);
/* Unpack a 7680-byte packed frame into 5120 u16 samples (canonical
 * 80x64 raster via the shared core's transposed unpack). */
gboolean gdix51c0_decode_frame (const guint8 *packed, gsize packed_len,
                                 guint16 *out);
/* Convert a decoded u16 frame to 8-bit via 1%/99% percentile stretch
 * (shared core normalize). @border is the interior inset. */
void gdix51c0_frame_to_8bit (const guint16 *src, guint border, guint8 *dst);
