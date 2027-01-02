/*
 * Goodix host-TLS sensor family - TLS-PSK session pump.
 *
 * See goodix-tls-session.h. Moved verbatim from goodix55a2.c's
 * tls_prepare/tls_feed/tls_handshake_step/tls_drain helpers; only the
 * device-specific fields became session state.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "goodix-tls-session.h"

#include "fpi-device.h"

#include <openssl/err.h>
#include <string.h>

static GError *
openssl_error (const char *message)
{
  unsigned long code = ERR_get_error ();
  g_autofree char *detail = NULL;

  if (code)
    detail = g_strdup (ERR_error_string (code, NULL));
  else
    detail = g_strdup ("unknown OpenSSL error");

  return fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO,
                                   "%s: %s", message, detail);
}

static unsigned int
psk_server_cb (SSL                *ssl,
               const char         *identity,
               unsigned char      *psk,
               unsigned int        max_psk_len)
{
  GoodixTlsSession *session;

  session = SSL_CTX_get_app_data (SSL_get_SSL_CTX (ssl));
  if (!session || !session->identity ||
      g_strcmp0 (identity, session->identity) != 0 ||
      max_psk_len < GOODIX_TLS_SESSION_PSK_LEN)
    return 0;

  memcpy (psk, session->psk, GOODIX_TLS_SESSION_PSK_LEN);
  return GOODIX_TLS_SESSION_PSK_LEN;
}

GoodixTlsSession *
goodix_tls_session_new_with_cipher (const guint8 psk[GOODIX_TLS_SESSION_PSK_LEN],
                                   const char  *identity,
                                   const char  *cipher,
                                   GError     **error)
{
  GoodixTlsSession *session;
  BIO *rbio;
  BIO *wbio;

  if (!cipher)
    cipher = GOODIX_TLS_SESSION_CIPHER;

  g_return_val_if_fail (psk != NULL && identity != NULL, NULL);

  session = g_new0 (GoodixTlsSession, 1);
  memcpy (session->psk, psk, GOODIX_TLS_SESSION_PSK_LEN);
  session->identity = identity;

  ERR_clear_error ();

  session->ctx = SSL_CTX_new (TLS_server_method ());
  if (!session->ctx)
    goto failure;
  if (!SSL_CTX_set_min_proto_version (session->ctx, TLS1_2_VERSION) ||
      !SSL_CTX_set_max_proto_version (session->ctx, TLS1_2_VERSION) ||
      !SSL_CTX_set_cipher_list (session->ctx, cipher))
    goto failure;
  SSL_CTX_set_app_data (session->ctx, session);
  SSL_CTX_set_psk_server_callback (session->ctx, psk_server_cb);

  session->ssl = SSL_new (session->ctx);
  rbio = BIO_new (BIO_s_mem ());
  wbio = BIO_new (BIO_s_mem ());
  if (!session->ssl || !rbio || !wbio)
    {
      BIO_free (rbio);
      BIO_free (wbio);
      goto failure;
    }

  SSL_set_bio (session->ssl, rbio, wbio);
  session->rbio = SSL_get_rbio (session->ssl);
  session->wbio = SSL_get_wbio (session->ssl);
  SSL_set_accept_state (session->ssl);
  return session;

failure:
  g_propagate_error (error, openssl_error ("Failed to initialize TLS session"));
  goodix_tls_session_free (session);
  return NULL;
}

GoodixTlsSession *
goodix_tls_session_new (const guint8 psk[GOODIX_TLS_SESSION_PSK_LEN],
                        const char  *identity,
                        GError     **error)
{
  return goodix_tls_session_new_with_cipher (psk, identity, NULL, error);
}

void
goodix_tls_session_free (GoodixTlsSession *session)
{
  if (!session)
    return;
  if (session->ssl)
    SSL_free (session->ssl);
  if (session->ctx)
    SSL_CTX_free (session->ctx);
  explicit_bzero (session->psk, sizeof (session->psk));
  g_free (session);
}

gboolean
goodix_tls_session_feed (GoodixTlsSession *session,
                         const guint8     *data,
                         gsize             length,
                         GError          **error)
{
  if (length > (gsize) G_MAXINT)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "TLS record exceeds maximum BIO write size");
      return FALSE;
    }
  if (BIO_write (session->rbio, data, (gint) length) != (gint) length)
    {
      g_propagate_error (error, openssl_error ("Failed to feed TLS session"));
      return FALSE;
    }

  return TRUE;
}

gboolean
goodix_tls_session_handshake_step (GoodixTlsSession *session,
                                    GError          **error)
{
  int result = SSL_do_handshake (session->ssl);
  int ssl_error;

  if (result == 1)
    {
      session->ready = TRUE;
      return TRUE;
    }

  ssl_error = SSL_get_error (session->ssl, result);
  if (ssl_error == SSL_ERROR_WANT_READ || ssl_error == SSL_ERROR_WANT_WRITE)
    return TRUE;

  g_propagate_error (error, openssl_error ("TLS handshake failed"));
  return FALSE;
}

gboolean
goodix_tls_session_is_ready (GoodixTlsSession *session)
{
  return session->ready;
}

GByteArray *
goodix_tls_session_drain (GoodixTlsSession *session,
                          GError          **error)
{
  GByteArray *result = g_byte_array_new ();
  guint8 buffer[1024];

  while (BIO_ctrl_pending (session->wbio))
    {
      gint length = BIO_read (session->wbio, buffer, sizeof (buffer));

      if (length <= 0)
        {
          g_byte_array_unref (result);
          g_propagate_error (error,
                             openssl_error ("Failed to drain TLS session"));
          return NULL;
        }
      g_byte_array_append (result, buffer, length);
    }

  return result;
}

gssize
goodix_tls_session_read (GoodixTlsSession *session,
                         guint8           *buffer,
                         gsize             max_length,
                         GError          **error)
{
  gint to_read = (gint) MIN (max_length, (gsize) G_MAXINT);
  gint length;
  int ssl_error;

  if (to_read == 0)
    return 0;

  length = SSL_read (session->ssl, buffer, to_read);
  if (length > 0)
    return length;

  ssl_error = SSL_get_error (session->ssl, length);
  if (ssl_error == SSL_ERROR_WANT_READ ||
      ssl_error == SSL_ERROR_WANT_WRITE ||
      ssl_error == SSL_ERROR_ZERO_RETURN)
    return 0;

  g_propagate_error (error, openssl_error ("Failed to decrypt TLS data"));
  return -1;
}
