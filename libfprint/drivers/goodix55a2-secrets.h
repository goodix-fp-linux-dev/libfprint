/*
 * Goodix GF3206 - pairing-key (PSK) selection.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * (at your option) any later version of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 */

#pragma once

#include <glib.h>

#include "goodix-tls-psk.h"

/* GF3206/RTSEC preset-PSK keys and hashes are 32 bytes. */
#define GOODIX55A2_PSK_LEN GOODIX_TLS_PSK_LEN
#define GOODIX55A2_PSK_FILE_ENV "GOODIX55A2_PSK_FILE"
#define GOODIX55A2_PSK_FILE_DEFAULT "/etc/goodix55a2/psk.hex"

/* PMK hash of the all-zero PSK (TLV 0xbb020007). */
const guint8 *goodix55a2_zero_psk_hash (void);

/*
 * Load a PSK key file: two lines of 64 hex characters, the 32-byte PSK
 * first and its 32-byte PMK hash second. Returns TRUE on success.
 */
gboolean goodix55a2_psk_load_file (const char  *path,
                                   guint8       psk[GOODIX55A2_PSK_LEN],
                                   guint8       hash[GOODIX55A2_PSK_LEN],
                                   GError     **error);

/*
 * Select the PSK and expected PMK hash to use for this open.
 *
 * If a valid key file is present the sensor keeps its existing (e.g.
 * Windows-paired) PSK and nothing is written to it; *custom is set TRUE.
 * Without a key file the all-zero PSK and its hash are selected and
 * *custom is set FALSE. A missing default path silently selects the
 * zero PSK, while an explicitly named path (explicit_path TRUE) that
 * cannot be loaded fails with an error in @error.
 */
gboolean goodix55a2_psk_select (const char  *path,
                                gboolean     explicit_path,
                                guint8       psk[GOODIX55A2_PSK_LEN],
                                guint8       hash[GOODIX55A2_PSK_LEN],
                                gboolean    *custom,
                                GError     **error);

/*
 * Check a PRESET_PSK_READ (0xe4) reply payload for TLV 0xbb020007
 * against @expected_hash. Returns TRUE if the hash matches, FALSE (with
 * no error set) if it does not. Malformed replies return FALSE with an
 * error set.
 */
gboolean goodix55a2_check_pmk_hash (const guint8  *payload,
                                    gsize          payload_len,
                                    const guint8  *expected_hash,
                                    GError       **error);

/*
 * One-shot, consent-armed in-driver zero-PSK reset request.
 *
 * The standalone goodix55a2-psk-tool creates
 * GOODIX55A2_PSK_RESET_REQUEST_PATH after the administrator explicitly
 * confirms the Windows-Hello-breaking reset. The driver acts only when the
 * file exists and contains the exact magic token; it consumes (unlinks) the
 * request before performing the write.
 */
gboolean goodix55a2_reset_request_present (void);
void     goodix55a2_reset_request_consume (void);
