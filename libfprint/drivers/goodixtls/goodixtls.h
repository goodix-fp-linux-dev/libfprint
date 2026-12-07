// Goodix Tls driver for libfprint

// Copyright (C) 2021 Alexander Meiler <alex.meiler@protonmail.com>
// Copyright (C) 2021 Matthieu CHARETTE <matthieu.charette@gmail.com>
// Copyright (C) 2021 Natasha England-Elbro <ashenglandelbro@protonmail.com>

// This library is free software; you can redistribute it and/or
// modify it under the terms of the GNU Lesser General Public
// License as published by the Free Software Foundation; either
// version 2.1 of the License, or (at your option) any later version.

// This library is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
// Lesser General Public License for more details.

// You should have received a copy of the GNU Lesser General Public
// License along with this library; if not, write to the Free Software
// Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA

#pragma once

#include <glib.h>

struct _GoodixTlsServer;


/**
 * @brief TLS server context for goodix devices
 * @details This works by creating an openssl TLS server and a socket for the client and server end.
 * Raw data is read and written on the client-side and is intended to be passed directly to and from
 * the sensor (so it acts as the client). The server-side meanwhile provides a way to decrypt the data
 * from the sensor by reading out of the server socket with openssl
 * @struct GoodixTlsServer
 */
typedef struct _GoodixTlsServer
{
  gpointer  user_data;  // Passed to all callbacks

  SSL_CTX  *ssl_ctx;
  SSL      *ssl_layer;

  int       sock_fd;
  int       client_fd;

  pthread_t serve_thread;
  gboolean  serve_thread_started;

  /* Result of the handshake started by goodix_tls_server_init(), written by
   * the serve thread: 0 while SSL_accept() is running, 1 once it completed
   * and -1 when it failed. Read with g_atomic_int_get().
   */
  gint      handshake_state;
  gchar     handshake_error[256];

  /* TLS PSK for this handshake. A device driver can set the key it read
   * from the sensor; when psk_len is 0 the legacy all-zero key is used.
   */
  guint8    psk[32];
  guint16   psk_len;
} GoodixTlsServer;

/**
 * @brief Select the PSK used for the next TLS handshake
 *
 * Devices such as the GM168 expose a digest of their stored PSK, so the
 * driver can pick the matching key instead of assuming the all-zero key.
 * Passing length 0 restores the legacy all-zero key.
 *
 * @param self server context
 * @param psk key bytes, may be NULL when length is 0
 * @param length key length, at most 32
 */
void goodix_tls_server_set_psk (GoodixTlsServer *self,
                                const guint8    *psk,
                                guint16          length);

/**
 * @brief Initalise the server
 *
 * @param self context to init
 * @param error output error
 * @return gboolean TRUE on success, FALSE otherwise
 */
gboolean goodix_tls_server_init (GoodixTlsServer *self,
                                 GError         **error);

/**
 * @brief Wait for the TLS handshake started by goodix_tls_server_init()
 *
 * @param self server context
 * @param timeout_ms how long to wait for SSL_accept() to finish
 * @param error set when the handshake failed or did not finish in time
 * @return gboolean TRUE when the handshake completed
 */
gboolean goodix_tls_server_wait_handshake (GoodixTlsServer *self,
                                           guint            timeout_ms,
                                           GError         **error);

/**
 * @brief Read a message from the server side of the TLS connection.
 *  i.e. decrypt the message last written with goodix_tls_client_write()
 *
 * @param self server context
 * @param data buffer to read the data into
 * @param length length of the data expected, buffer should be at least this size
 * @param error output error
 * @return int bytes read or <=0 in case of error
 */
int goodix_tls_server_read (GoodixTlsServer *self,
                            guint8          *data,
                            guint32          length,
                            GError         **error);

/**
 * @brief Write a message directly to the client end of the TLS connection.
 *  This should be used to dump encrypted data directly from the device
 *  to be decrypted by goodix_tls_server_read()
 *
 * @param self
 * @param data buffer to write
 * @param length length of data to be written
 * @return int bytes written or -1 in case of error
 */
int goodix_tls_client_write (GoodixTlsServer *self,
                             guint8          *data,
                             guint16          length);

/**
 * @brief Read an encrypted response from the client end of the TLS connection.
 *  This is needed for e.g. handshaking
 *
 * @param self
 * @param data buffer to read into
 * @param length length of buffer
 * @return int bytes read or -1 for error or 0 for EOF
 */
int goodix_tls_client_read (GoodixTlsServer *self,
                            guint8          *data,
                            guint16          length);

/**
 * @brief Shutdown the TLS server
 *
 * @param self context to shutdown
 * @param error output error
 * @return gboolean TRUE on success, FALSE otherwise
 */
gboolean goodix_tls_server_deinit (GoodixTlsServer *self,
                                   GError         **error);
