/*
 * Goodix host-TLS sensor family - shared config/OTP calibration core.
 *
 * See goodix-tls-config.h. Algorithms moved verbatim from goodix55a2.c.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "goodix-tls-config.h"

#include "fpi-byte-utils.h"
#include "fpi-device.h"

#include <string.h>

gint
goodix_tls_config_find_entry (GByteArray *config,
                              guint8      section,
                              guint16     tag)
{
  guint base, size, i;

  if (!config || 2u + (guint) section * 2u >= config->len)
    return -1;
  base = config->data[1 + section * 2];
  size = config->data[2 + section * 2];
  if (base + size > config->len)
    return -1;

  for (i = base; i + 4 <= base + size; i += 4)
    {
      if (FP_READ_UINT16_LE (config->data + i) == tag)
        return i + 2;
    }
  return -1;
}

void
goodix_tls_config_fix_checksum (GByteArray *config)
{
  guint sum = 0xa5a5;
  gsize i;

  g_return_if_fail (config != NULL && config->len >= 2);

  for (i = 0; i + 2 < config->len; i += 2)
    sum = (sum + FP_READ_UINT16_LE (config->data + i)) & 0xffff;
  sum = (0x10000 - sum) & 0xffff;
  config->data[config->len - 2] = sum & 0xff;
  config->data[config->len - 1] = sum >> 8;
}

gboolean
goodix_tls_config_apply_otp (GByteArray    *config,
                              const guint8  *otp,
                              gsize          otp_len,
                              GError       **error)
{
  gint offset;
  guint8 v;
  guint16 tcode;
  guint8 diff;

  if (otp_len < 0x18 || otp[0x16] == 0 ||
      otp[0x16] + otp[0x17] != 0xff)
    return FALSE;

  v = otp[0x16];
  tcode = ((v >> 4) + 1) << 4;
  diff = ((((v & 0xf) + 2) * 100 << 8) / tcode / 3) >> 4;

  offset = goodix_tls_config_find_entry (config, 4, 0x5c);
  if (offset < 0)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR,
                           FP_DEVICE_ERROR_PROTO,
                           "config has no tcode entry");
      return FALSE;
    }
  config->data[offset] = tcode & 0xff;
  config->data[offset + 1] = tcode >> 8;

  offset = goodix_tls_config_find_entry (config, 2, 0x82);
  if (offset < 0)
    {
      g_set_error_literal (error, FP_DEVICE_ERROR,
                           FP_DEVICE_ERROR_PROTO,
                           "config has no FDT delta entry");
      return FALSE;
    }
  config->data[offset + 1] = diff;

  return TRUE;
}
