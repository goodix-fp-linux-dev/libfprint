/*
 * Goodix 27c6:581a (Xiaomi GM168) driver — header.
 *
 * Port of the community goodixtls581a driver (PR #48, fork of
 * Space-Dev0) onto the shared goodix-tls-* cores. The original
 * socketpair/pthread/blocking-SSL_read base class (FpiDeviceGoodixTls)
 * is replaced by the 55x4 SSM + memory-BIO session pump. Activation,
 * SPI liveness (chip-ID 00 00 00 00 retry) and OTP patching follow the
 * fork, including its digest-based PSK selection.
 *
 * UNVALIDATED ON HARDWARE: no 581a device or capture exists in this
 * tree. Constants, config blob and payloads are carried over from the
 * fork unmodified. Opt-in only (-Ddrivers=...,goodix581a), not in
 * default_drivers.
 *
 * Copyright (C) 2021 Alexander Meiler, Matthieu CHARETTE, Alireza S.N.
 * Copyright (C) 2026 Elvin Starry (port)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#pragma once

#include <glib.h>

#include "goodix-tls-image.h"

#include "goodix581a-profile.h"

/* Command exchanges use the short timeout; image captures (Mode 1
 * reference + Mode 5 live, via start_capture) use the long one: the
 * Windows driver waits 1500 ms twice for an image, and a padded reply
 * can leave a larger URB incomplete; the image arrives after the 0x20
 * acknowledgement. Matches the original's image_timeout = 5000. */
#define GOODIX581A_USB_TIMEOUT 3000
#define GOODIX581A_IMAGE_TIMEOUT 5000
#define GOODIX581A_MAX_TRANSFER 32768 /* 0x8000, bulk-IN URB size */
