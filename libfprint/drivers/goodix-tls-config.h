/*
 * Goodix host-TLS sensor family - shared config/OTP calibration core.
 *
 * 256-byte device config helpers shared by the Goodix non-MoC USB
 * sensors (GF3206/55a2, 55x4, 511x, ...): section/tag entry lookup,
 * trailing checksum fixup and OTP-derived tcode / FDT-delta patching.
 * Sensor-specific config blobs stay in the per-device profiles.
 *
 * Behavior is byte-identical to the original 55a2 implementations.
 * Behavior is pinned by tests/test-goodix55a2.c.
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

/* Offset of the value of the first 4-byte entry with @tag in @section,
 * or -1 if the section is out of range or the tag is absent. */
gint goodix_tls_config_find_entry (GByteArray *config, guint8 section, guint16 tag);

/* Recompute the trailing two-byte checksum over @config. */
void goodix_tls_config_fix_checksum (GByteArray *config);

/* Patch @config from the OTP calibration bytes at 0x16/0x17. Returns
 * FALSE with no error set when the OTP is missing or invalid; sets
 * @error and returns FALSE when a required config entry is absent. */
gboolean goodix_tls_config_apply_otp (GByteArray *config, const guint8 *otp,
                                      gsize otp_len, GError **error);
