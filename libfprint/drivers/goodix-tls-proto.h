/*
 * Goodix host-TLS sensor family - plaintext command-container protocol.
 *
 * Shared framing for the Goodix non-MoC USB sensors (GF3206/55a2, 55x4,
 * 511x, GM168, ...): the outer 0xA0 message pack, the inner
 * cmd/len/payload/checksum protocol packet, the 0xB0/0xB2 container types
 * and the reply parsers. The TLS-PSK session itself is a separate layer.
 *
 * This module is intentionally independent of any one device profile so the
 * per-device drivers can share byte-identical framing. Behavior is pinned by
 * tests/test-goodix55a2.c golden vectors and a cross-implementation
 * equivalence test against the community goodixtls encoder.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#pragma once

#include <glib.h>

/* Outer container type bytes. */
#define GOODIX_TLS_PACK_COMMAND 0xa0
#define GOODIX_TLS_PACK_TLS     0xb0
#define GOODIX_TLS_PACK_IMAGE   0xb2

/* The image container carries an extended header before the pixel payload. */
#define GOODIX_TLS_IMAGE_HEADER_SIZE 13

/*
 * Build an outer 0xA0 command packet: inner is cmd + len16 + payload +
 * checksum, wrapped in an outer header and zero-padded to a 64-byte boundary.
 * Returns a new GByteArray.
 */
GByteArray *goodix_tls_build_command (guint8        command,
                                      const guint8 *payload,
                                      gsize         payload_len);

/* Build a 0xB0 TLS-data container (same outer framing, different type byte). */
GByteArray *goodix_tls_build_tls (const guint8 *payload,
                                  gsize         payload_len);

/* Validate an outer container's header checksum and declared length. */
gboolean goodix_tls_validate_container (const guint8 *data,
                                        gsize         length,
                                        guint8        expected_type,
                                        GError      **error);

/* Parse a 0xA0 command reply into its inner payload. */
gboolean goodix_tls_parse_command_reply (const guint8  *data,
                                         gsize          length,
                                         guint8         expected_command,
                                         const guint8 **payload,
                                         gsize         *payload_len,
                                         GError       **error);

/* Parse a 0xB0 acknowledgement; the ACK payload echoes the command and status. */
gboolean goodix_tls_parse_command_ack (const guint8 *data,
                                       gsize         length,
                                       guint8        acknowledged_command,
                                       GError      **error);

/* Parse a 0xB0 TLS container into its payload. */
gboolean goodix_tls_parse_tls_reply (const guint8  *data,
                                     gsize          length,
                                     const guint8 **payload,
                                     gsize         *payload_len,
                                     GError       **error);

/* Parse a 0xB2 image container, skipping its extended image header. */
gboolean goodix_tls_parse_image_reply (const guint8  *data,
                                       gsize          length,
                                       const guint8 **payload,
                                       gsize         *payload_len,
                                       GError       **error);
