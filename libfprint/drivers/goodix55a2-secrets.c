/*
 * Goodix GF3206 - pairing-key (PSK) profile policy.
 *
 * This is the RTSEC/55a2-specific binding over the shared goodix-tls-psk
 * core: it supplies the PMK hash of the well-known all-zero PSK, the default
 * key-file location and the consent-token path/magic. The file/TLV/token
 * mechanics live in goodix-tls-psk.c.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 */

#define FP_COMPONENT "goodix55a2"

#include "fpi-log.h"
#include "goodix55a2-secrets.h"
#include "goodix55a2-psk-provision.h"

#include <string.h>
#include <errno.h>

/* PMK hash reported by a sensor provisioned with the all-zero PSK. This is
 * the RTSEC/55x4 family constant (not plain SHA-256 of the zero PSK). */
static const guint8 zero_psk_hash[GOODIX55A2_PSK_LEN] = {
  0x81, 0xb8, 0xff, 0x49, 0x06, 0x12, 0x02, 0x2a,
  0x12, 0x1a, 0x94, 0x49, 0xee, 0x3a, 0xad, 0x27,
  0x92, 0xf3, 0x2b, 0x9f, 0x31, 0x41, 0x18, 0x2c,
  0xd0, 0x10, 0x19, 0x94, 0x5e, 0xe5, 0x03, 0x61,
};

const guint8 *
goodix55a2_zero_psk_hash (void)
{
  return zero_psk_hash;
}

gboolean
goodix55a2_psk_load_file (const char  *path,
                          guint8       psk[GOODIX55A2_PSK_LEN],
                          guint8       hash[GOODIX55A2_PSK_LEN],
                          GError     **error)
{
  return goodix_tls_psk_load_file (path, psk, hash, error);
}

gboolean
goodix55a2_psk_select (const char  *path,
                       gboolean     explicit_path,
                       guint8       psk[GOODIX55A2_PSK_LEN],
                       guint8       hash[GOODIX55A2_PSK_LEN],
                       gboolean    *custom,
                       GError     **error)
{
  g_autoptr(GError) load_error = NULL;

  g_return_val_if_fail (path != NULL, FALSE);
  g_return_val_if_fail (psk != NULL && hash != NULL, FALSE);

  memset (psk, 0, GOODIX55A2_PSK_LEN);
  memcpy (hash, zero_psk_hash, GOODIX55A2_PSK_LEN);
  if (custom)
    *custom = FALSE;

  /* The default path is optional; an explicitly named one must load. */
  if (!explicit_path && !g_file_test (path, G_FILE_TEST_EXISTS))
    {
      fp_dbg ("no PSK file at %s; using the zero PSK", path);
      return TRUE;
    }
  if (!goodix_tls_psk_load_file (path, psk, hash, &load_error))
    {
      memset (psk, 0, GOODIX55A2_PSK_LEN);
      memcpy (hash, zero_psk_hash, GOODIX55A2_PSK_LEN);
      if (explicit_path)
        {
          g_propagate_error (error, g_steal_pointer (&load_error));
          return FALSE;
        }
      fp_warn ("ignoring PSK file %s: %s; falling back to the zero PSK",
               path, load_error->message);
      return TRUE;
    }

  fp_info ("using the PSK from %s (the sensor keeps its existing "
           "pairing key)", path);
  if (custom)
    *custom = TRUE;
  return TRUE;
}

gboolean
goodix55a2_check_pmk_hash (const guint8  *payload,
                           gsize          payload_len,
                           const guint8  *expected_hash,
                           GError       **error)
{
  return goodix_tls_psk_check_pmk_hash (payload, payload_len,
                                        expected_hash, error);
}

gboolean
goodix55a2_reset_request_present (void)
{
  return goodix_tls_psk_reset_request_present (
    GOODIX55A2_PSK_RESET_REQUEST_PATH,
    GOODIX55A2_PSK_RESET_REQUEST_MAGIC);
}

void
goodix55a2_reset_request_consume (void)
{
  if (!goodix_tls_psk_reset_request_consume (
        GOODIX55A2_PSK_RESET_REQUEST_PATH))
    fp_warn ("goodix55a2: could not remove PSK reset request %s: %s",
             GOODIX55A2_PSK_RESET_REQUEST_PATH, g_strerror (errno));
}
