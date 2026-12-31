/*
 * Goodix GF3206 - pairing-key (PSK) selection. See goodix55a2-secrets.h.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * (at your option) any later version of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 */

#define FP_COMPONENT "goodix55a2"

#include "fp-device.h"
#include "fpi-log.h"
#include "goodix55a2-secrets.h"
#include "goodix55a2-psk-provision.h"

#include <string.h>
#include <unistd.h>
#include <errno.h>

/* PMK hash reported by a sensor provisioned with the all-zero PSK. */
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

/* Parse one 64-char hex line into exactly GOODIX55A2_PSK_LEN bytes. */
static gboolean
parse_hex_line (const char   *line,
                guint8       *out)
{
  gsize n = 0;

  for (const char *p = line; *p && *p != '\n' && *p != '\r'; p++)
    {
      int hi, lo;

      if (g_ascii_isspace (*p))
        continue;
      hi = g_ascii_xdigit_value (p[0]);
      lo = p[1] ? g_ascii_xdigit_value (p[1]) : -1;
      if (hi < 0 || lo < 0 || n >= GOODIX55A2_PSK_LEN)
        return FALSE;
      out[n++] = (guint8) ((hi << 4) | lo);
      p++;
    }
  return n == GOODIX55A2_PSK_LEN;
}

gboolean
goodix55a2_psk_load_file (const char  *path,
                          guint8       psk[GOODIX55A2_PSK_LEN],
                          guint8       hash[GOODIX55A2_PSK_LEN],
                          GError     **error)
{
  g_autofree char *contents = NULL;
  g_auto(GStrv) lines = NULL;
  guint8 tmp_psk[GOODIX55A2_PSK_LEN];
  guint8 tmp_hash[GOODIX55A2_PSK_LEN];

  g_return_val_if_fail (path != NULL, FALSE);
  g_return_val_if_fail (psk != NULL && hash != NULL, FALSE);

  if (!g_file_get_contents (path, &contents, NULL, error))
    return FALSE;

  memset (tmp_psk, 0, sizeof (tmp_psk));
  memset (tmp_hash, 0, sizeof (tmp_hash));
  lines = g_strsplit (contents, "\n", 3);
  if (g_strv_length (lines) < 2 ||
      !parse_hex_line (lines[0], tmp_psk) ||
      !parse_hex_line (lines[1], tmp_hash))
    {
      explicit_bzero (tmp_psk, sizeof (tmp_psk));
      explicit_bzero (tmp_hash, sizeof (tmp_hash));
      explicit_bzero (contents, strlen (contents));
      g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                   "expected two lines of 64 hex characters (PSK, then PMK "
                   "hash)");
      return FALSE;
    }

  memcpy (psk, tmp_psk, sizeof (tmp_psk));
  memcpy (hash, tmp_hash, sizeof (tmp_hash));
  explicit_bzero (tmp_psk, sizeof (tmp_psk));
  explicit_bzero (tmp_hash, sizeof (tmp_hash));
  explicit_bzero (contents, strlen (contents));
  return TRUE;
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
  if (!goodix55a2_psk_load_file (path, psk, hash, &load_error))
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
  /* Reply payload: status, TLV flags 0xbb020007 (LE), length 0x20, hash. */
  static const guint8 prefix[] = {
    0x00, 0x07, 0x00, 0x02, 0xbb, 0x20, 0x00, 0x00, 0x00,
  };

  g_return_val_if_fail (payload != NULL, FALSE);
  g_return_val_if_fail (expected_hash != NULL, FALSE);

  if (payload_len != sizeof (prefix) + GOODIX55A2_PSK_LEN ||
      memcmp (payload, prefix, sizeof (prefix)) != 0)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Invalid GF3206 PMK query response");
      return FALSE;
    }

  return memcmp (payload + sizeof (prefix), expected_hash,
                 GOODIX55A2_PSK_LEN) == 0;
}

gboolean
goodix55a2_reset_request_present (void)
{
  g_autofree gchar *contents = NULL;
  gsize length = 0;

  /* The file is root-only (0700 state directory), so its presence already
   * represents an administrator action. The magic token additionally guards
   * against empty or accidentally-created files. */
  if (!g_file_get_contents (GOODIX55A2_PSK_RESET_REQUEST_PATH,
                            &contents, &length, NULL))
    return FALSE;

  if (length == 0 || length > 4096)
    return FALSE;

  return g_strstr_len (contents, (gssize) length,
                       GOODIX55A2_PSK_RESET_REQUEST_MAGIC) != NULL;
}

void
goodix55a2_reset_request_consume (void)
{
  /* One-shot: remove the consent token before the PSK write so a failed or
   * interrupted reset can never turn into repeated automatic writes. */
  if (unlink (GOODIX55A2_PSK_RESET_REQUEST_PATH) != 0)
    fp_warn ("goodix55a2: could not remove PSK reset request %s: %s",
             GOODIX55A2_PSK_RESET_REQUEST_PATH, g_strerror (errno));
}
