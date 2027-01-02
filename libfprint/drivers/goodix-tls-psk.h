/*
 * Goodix host-TLS sensor family - preset-PSK key handling.
 *
 * Shared PSK primitives for the Goodix non-MoC USB sensors: the two-line
 * hex key file (PSK + PMK hash), the preset-PSK-read TLV reply check, and
 * the one-shot consent-token file used by out-of-band provisioning.
 *
 * Device profiles supply their own expected/default PMK hash and file
 * locations; the wire format and file handling are common.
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

#define GOODIX_TLS_PSK_LEN 32

/*
 * Load a two-line hex key file: the 32-byte PSK on line 1 and its 32-byte
 * PMK hash on line 2. Blank lines are not skipped (the format is exactly two
 * hex lines); the parser tolerates whitespace/CRLF within a line. Secret
 * material is scrubbed before returning.
 */
gboolean goodix_tls_psk_load_file (const char  *path,
                                   guint8       psk[GOODIX_TLS_PSK_LEN],
                                   guint8       hash[GOODIX_TLS_PSK_LEN],
                                   GError     **error);

/*
 * Validate a preset-PSK-read (0xe4, TLV 0xbb020007) reply payload against
 * the expected PMK hash. Returns TRUE only for a well-formed reply whose
 * hash matches; FALSE with @error set for a malformed reply, or FALSE with
 * no error for a valid reply whose hash simply differs.
 */
gboolean goodix_tls_psk_check_pmk_hash (const guint8  *payload,
                                        gsize          payload_len,
                                        const guint8  *expected_hash,
                                        GError       **error);

/*
 * Return TRUE if @path exists, is a regular-sized token file and contains
 * @magic. Both the path and the magic are profile-specific.
 */
gboolean goodix_tls_psk_reset_request_present (const char *path,
                                               const char *magic);

/*
 * Remove the one-shot consent token. Returns TRUE if it was unlinked.
 * The caller owns any logging.
 */
gboolean goodix_tls_psk_reset_request_consume (const char *path);
