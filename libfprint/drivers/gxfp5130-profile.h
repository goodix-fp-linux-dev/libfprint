/*
 * Goodix GXFP5130 (ACPI GXFP5130:00, eSPI) — static profile data.
 *
 * Geometry descriptor / decode modes, kernel uAPI constants and the
 * PSK model. No GObject: linked into the unit test directly.
 *
 * Transport: kernel module exposes misc char device /dev/gxfp
 * (gxfp_uapi.c, ACPI ID GXFP5130). Userspace writes
 * [gxfp_tx_pkt_hdr][MP payload] and reads [gxfp_tap_hdr][payload]
 * records; the kernel builds the 4-byte MP header (flags+len+cksum)
 * and strips it on RX. The sensor is TLS-PSK (host is TLS server);
 * the kernel only transports MP frames — TLS is done in userspace
 * (upstream mbedtls, here the shared OpenSSL goodix-tls-session core,
 * same PSK-AES128-CBC-SHA256 cipher and "Client_identity").
 * Image formats are upstream's Milan (54x176, 0x39c0 bytes) and
 * Chicago (64x80) 12-bit packed decoders, ported verbatim in shape.
 *
 * PSK: per-device 32 bytes in the MCU BB010002 provisioning blob;
 * host copy at /var/lib/fprintd/gxfp/psk_raw32.bin (FP_GXFP_PSK).
 * NO default/key material is baked in (unlike USB family profiles):
 * without a provisioned PSK the device cannot handshake.
 *
 * UNVALIDATED ON HARDWARE: no GXFP5130 device or capture exists in
 * this tree. Opt-in only (-Ddrivers=...,gxfp5130).
 *
 * Copyright (C) 2026 (port)
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#pragma once

#include <glib.h>

#define GXFP5130_ACPI_ID "GXFP5130"
#define GXFP5130_DEV_PATH "/dev/gxfp"
#define GXFP5130_DEFAULT_PSK_PATH "/var/lib/fprintd/gxfp/psk_raw32.bin"
#define GXFP5130_PSK_LEN 32
#define GXFP5130_PSK_IDENTITY "Client_identity"
#define GXFP5130_ENROLL_SAMPLES 16
#define GXFP5130_WIDTH 176
#define GXFP5130_HEIGHT 54
#define GXFP5130_FRAME_SIZE (GXFP5130_WIDTH * GXFP5130_HEIGHT)

/* Kernel uAPI (kernel/include/uapi/linux/gxfp_ioctl.h). */
#define GXFP5130_IOCTL_MAGIC 'G'
#define GXFP5130_IOCTL_FLUSH_RXQ _IO(GXFP5130_IOCTL_MAGIC, 0x11)
#define GXFP5130_TX_PAYLOAD_MAX 508u
#define GXFP5130_TAP_PAYLOAD_MAX (128u * 1024u)

/* MP (Goodix) frame types: flags = (type << 4). */
#define GXFP5130_MP_TYPE_CMD 0x0A
#define GXFP5130_MP_TYPE_TLS 0x0B
#define GXFP5130_MP_TYPE_NOTICE 0x0C
#define GXFP5130_MP_FLAGS_FROM_TYPE(t) ((guint8) (((t) & 0x0F) << 4))

/* Plain (pre-TLS) commands. */
#define GXFP5130_CMD_TLS_SERVER_INIT 0xD0
#define GXFP5130_CMD_GET_IMAGE 0x20
#define GXFP5130_CMD_ACK 0xB0
#define GXFP5130_CHECKSUM_SEED 0xAA

typedef struct {
  guint32 len; /* protocol payload bytes */
  guint32 type; /* MP type (flags >> 4) */
  guint32 rsvd0;
  guint64 ts_ns;
  guint8 head16[16];
} Gxfp5130TapHdr; /* 32 bytes, LE, on the wire */

typedef struct {
  guint8 mp_flags;
  guint8 pad0;
  guint16 payload_len;
  guint32 flags;
} Gxfp5130TxPktHdr; /* 8 bytes, LE, on the wire */

typedef enum {
  GXFP5130_DECODE_AUTO = 0,
  GXFP5130_DECODE_MILANG_RAW, /* 0x39c0, 54 rows x 176 cols */
  GXFP5130_DECODE_MILANG_NAV, /* 0x0540, 54 x 16 */
  GXFP5130_DECODE_CHICAGOH_RAW, /* 0x1e00, 64 x 80 */
  GXFP5130_DECODE_CHICAGOH_NAV, /* 0x0960, 64 x 25 */
  GXFP5130_DECODE_CHICAGOH_RAW_U16LE, /* 0x2800, 64 x 80 */
  GXFP5130_DECODE_CHICAGOH_NAV_U16LE, /* 0x0c80, 64 x 25 */
} Gxfp5130DecodeMode;

typedef struct {
  guint16 *pixels;
  gint rows;
  gint cols;
} Gxfp5130DecodedImage;

typedef struct {
  Gxfp5130DecodeMode mode;
  const guint8 *payload;
  gsize payload_len;
} Gxfp5130DecodeAutoResult;

/* Proto checksum: seed - (cmd + decl_len bytes + payload bytes). */
guint8 gxfp5130_proto_checksum (guint8 cmd, guint16 decl_len,
                                 const guint8 *payload, gsize payload_len);
/* Build cmd + decl_len16 + payload + checksum frame. Returns length or -1. */
gssize gxfp5130_build_frame (guint8 cmd, const guint8 *payload, gsize payload_len,
                             guint8 *out, gsize out_cap);
/* Parse a frame; returns TRUE if structurally valid (checksum in out). */
gboolean gxfp5130_parse_goodix_body (const guint8 *buf, gsize buf_len,
                                     guint8 *cmd_out, guint16 *decl_len_out,
                                     const guint8 **payload_out, guint16 *payload_len_out,
                                     gboolean *cksum_ok_out);
/* Validate a tap record (hdr + payload, exact length). */
gboolean gxfp5130_parse_tap_record (const guint8 *data, gsize len,
                                    Gxfp5130TapHdr *hdr_out,
                                    const guint8 **payload_out, gsize *payload_len_out);
/* Serialize a write packet: tx header + payload. Returns total or -1. */
gssize gxfp5130_build_tx_packet (guint8 mp_type, const guint8 *payload, gsize payload_len,
                                 guint8 *out, gsize out_cap);

gboolean gxfp5130_decode_auto_detect (const guint8 *buf, gsize len,
                                      Gxfp5130DecodeAutoResult *res);
gboolean gxfp5130_decode_image (const guint8 *buf, gsize len, Gxfp5130DecodeMode mode,
                               Gxfp5130DecodedImage *out);
void gxfp5130_decoded_image_free (Gxfp5130DecodedImage *img);

/* Plaintext TLS-stream image sink: finds a cmd>>4==2 frame whose body
 * passes CRC32-MPEG2 (trailing 4 bytes, upstream byte order) and
 * stores its payload (5-byte header + body). */
typedef struct {
  guint8 hdr[5];
  guint8 *body;
  gsize body_len;
  gboolean have_oneframe;
} Gxfp5130PlainSink;
void gxfp5130_plain_sink_reset (Gxfp5130PlainSink *sink);
void gxfp5130_plain_scan (const guint8 *buf, gsize len, Gxfp5130PlainSink *sink);
gboolean gxfp5130_plain_sink_extract (Gxfp5130PlainSink *sink, guint8 out_hdr[5],
                                      guint8 **out_body, gsize *out_body_len);
/* Upstream fpn.c: abs-diff against dark frame, then interior min-max
 * stretch to 0..4095. dark may be NULL (stretch only). */
gboolean gxfp5130_fpn_correct (guint16 *pixels, gint rows, gint cols,
                               const Gxfp5130DecodedImage *dark);
