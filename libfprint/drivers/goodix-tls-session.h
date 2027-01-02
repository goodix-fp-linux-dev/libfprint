/*
 * Goodix host-TLS sensor family - TLS-PSK session pump.
 *
 * Shared OpenSSL PSK server session over in-memory BIOs for the Goodix
 * non-MoC USB sensors (GF3206/55a2, 55x4, 511x, ...). The sensor acts
 * as the TLS 1.2 PSK client; the host drives the handshake one flight at
 * a time: feed a received flight, step the handshake, drain the reply
 * flight, and decrypt application data once ready.
 *
 * The pump is transport-agnostic: callers own the 0xA0/0xB0 framing
 * (goodix-tls-proto.[ch]) and the SSM state machine. A profile supplies
 * only the 32-byte PSK and the PSK identity string. Behavior is
 * byte-identical to the original 55a2 tls_* helpers.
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
#include <openssl/ssl.h>

#define GOODIX_TLS_SESSION_PSK_LEN 32
#define GOODIX_TLS_SESSION_CIPHER "PSK-AES128-CBC-SHA256"
#define GOODIX_TLS_SESSION_IDENTITY "Client_identity"

typedef struct _GoodixTlsSession GoodixTlsSession;

struct _GoodixTlsSession
{
  SSL_CTX *ctx;
  SSL     *ssl;
  BIO     *rbio;
  BIO     *wbio;
  gboolean ready;
  guint8   psk[GOODIX_TLS_SESSION_PSK_LEN];
  const char *identity;
};

/* Create a fresh session bound to @psk (copied). @identity is not
 * copied; it must outlive the session. Returns NULL with @error set. */
GoodixTlsSession *goodix_tls_session_new (const guint8 psk[GOODIX_TLS_SESSION_PSK_LEN],
                                          const char  *identity,
                                          GError     **error);

/* Like goodix_tls_session_new but with a caller-chosen PSK cipher
 * suite (e.g. "PSK-AES128-GCM-SHA256" for GDIX51C0, whose MCU uses
 * GCM rather than the family CBC suite). */
GoodixTlsSession *goodix_tls_session_new_with_cipher (const guint8 psk[GOODIX_TLS_SESSION_PSK_LEN],
                                                      const char  *identity,
                                                      const char  *cipher,
                                                      GError     **error);

/* Destroy the session and scrub the PSK. */
void goodix_tls_session_free (GoodixTlsSession *session);

/* Feed a received TLS flight into the session's input BIO. */
gboolean goodix_tls_session_feed (GoodixTlsSession *session,
                                  const guint8     *data,
                                  gsize             length,
                                  GError          **error);

/* Advance the handshake once. Returns TRUE if the step is acceptable
 * (handshake complete, or more input/output is needed); FALSE with
 * @error set on a fatal handshake error. */
gboolean goodix_tls_session_handshake_step (GoodixTlsSession *session,
                                            GError          **error);

/* TRUE once the handshake has completed. */
gboolean goodix_tls_session_is_ready (GoodixTlsSession *session);

/* Drain all pending output flight bytes into a new GByteArray. */
GByteArray *goodix_tls_session_drain (GoodixTlsSession *session,
                                      GError          **error);

/* Decrypt application data into @buffer (up to @max_length bytes).
 * Returns the number of bytes read, or -1 with @error set. Returns 0
 * when more input is needed (SSL_ERROR_WANT_READ). */
gssize goodix_tls_session_read (GoodixTlsSession *session,
                                guint8           *buffer,
                                gsize             max_length,
                                GError          **error);
