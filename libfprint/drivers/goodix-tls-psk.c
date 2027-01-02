/*
 * Goodix host-TLS sensor family - preset-PSK key handling.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "goodix-tls-psk.h"

#include "fpi-device.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>

/* Parse one 64-char hex line into exactly GOODIX_TLS_PSK_LEN bytes. */
static gboolean
parse_hex_line (const char *line,
                guint8     *out)
{
  gsize n = 0;

  for (const char *p = line; *p && *p != '\n' && *p != '\r'; p++)
    {
      int hi, lo;

      if (g_ascii_isspace (*p))
        continue;
      hi = g_ascii_xdigit_value (p[0]);
      lo = p[1] ? g_ascii_xdigit_value (p[1]) : -1;
      if (hi < 0 || lo < 0 || n >= GOODIX_TLS_PSK_LEN)
        return FALSE;
      out[n++] = (guint8) ((hi << 4) | lo);
      p++;
    }
  return n == GOODIX_TLS_PSK_LEN;
}

gboolean
goodix_tls_psk_load_file (const char  *path,
                          guint8       psk[GOODIX_TLS_PSK_LEN],
                          guint8       hash[GOODIX_TLS_PSK_LEN],
                          GError     **error)
{
  g_autofree char *contents = NULL;
  g_auto(GStrv) lines = NULL;
  guint8 tmp_psk[GOODIX_TLS_PSK_LEN];
  guint8 tmp_hash[GOODIX_TLS_PSK_LEN];

  g_return_val_if_fail (path != NULL, FALSE);
  g_return_val_if_fail (psk != NULL && hash != NULL, FALSE);

  if (!g_file_get_contents (path, &contents, NULL, error))
    return FALSE;

  memset (tmp_psk, 0, sizeof (tmp_psk));
  memset (tmp_hash, 0, sizeof (tmp_hash));
  lines = g_strsplit (contents, "\n", 3);
  if (g_strv_length (lines) < 2 ||
      (lines[2] != NULL &&
       *g_strstrip (lines[2]) != '\0' &&
       lines[2][0] != '#') ||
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
goodix_tls_psk_check_pmk_hash (const guint8  *payload,
                              gsize          payload_len,
                              const guint8  *expected_hash,
                              GError       **error)
{
  /* Preset-PSK-read (0xe4) reply payload: status, TLV flags 0xbb020007 (LE),
   * length 0x20, then the 32-byte PMK hash. */
  static const guint8 prefix[] = {
    0x00, 0x07, 0x00, 0x02, 0xbb, 0x20, 0x00, 0x00, 0x00,
  };

  g_return_val_if_fail (payload != NULL, FALSE);
  g_return_val_if_fail (expected_hash != NULL, FALSE);

  if (payload_len != sizeof (prefix) + GOODIX_TLS_PSK_LEN ||
      memcmp (payload, prefix, sizeof (prefix)) != 0)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO,
                           "Invalid Goodix preset-PSK hash response");
      return FALSE;
    }

  return memcmp (payload + sizeof (prefix), expected_hash,
                 GOODIX_TLS_PSK_LEN) == 0;
}

gboolean
goodix_tls_psk_reset_request_present (const char *path,
                                      const char *magic)
{
  struct stat st;
  gchar buf[4097];
  gint fd;
  gssize nread;
  gsize total = 0;
  gchar *nl;

  g_return_val_if_fail (path != NULL && magic != NULL, FALSE);

  /* Open without following symlinks and verify ownership/file type. */
  fd = open (path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0)
    return FALSE;
  if (fstat (fd, &st) != 0 || !S_ISREG (st.st_mode) || st.st_uid != 0 ||
      st.st_size <= 0 || st.st_size > 4096)
    {
      close (fd);
      return FALSE;
    }

  while (total < (gsize) st.st_size)
    {
      nread = read (fd, buf + total, (gsize) st.st_size - total);
      if (nread < 0)
        {
          if (errno == EINTR)
            continue;
          close (fd);
          return FALSE;
        }
      if (nread == 0)
        break;
      total += (gsize) nread;
    }
  close (fd);
  buf[total] = '\0';

  /* Require exact match on the trimmed first line (not substring). */
  nl = strchr (buf, '\n');
  if (nl)
    *nl = '\0';
  g_strchomp (buf);
  return strcmp (buf, magic) == 0;
}

gboolean
goodix_tls_psk_reset_request_consume (const char *path)
{
  g_return_val_if_fail (path != NULL, FALSE);

  /* One-shot: remove the consent token before the PSK write so a failed or
   * interrupted reset can never turn into repeated automatic writes. */
  return unlink (path) == 0;
}
