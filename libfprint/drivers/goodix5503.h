/*
 * Goodix 27c6:5503 driver — header.
 *
 * Code-only port of the community goodixtls5503 driver
 * (vyrm1n-55a2/libfprint/drivers/goodixtls/goodix5503.c, fork of
 * goodix-fp-linux-dev/libfprint) onto the shared goodix-tls-* cores.
 * The original socketpair/pthread/blocking-SSL_read base class
 * (FpiDeviceGoodixTls) is replaced by the 55a2 SSM + memory-BIO
 * session pump. The scan flow is the fork's touch capture: FDT mode,
 * empty-frame calibration, FDT down, one 64x80 image, FDT up.
 *
 * UNVALIDATED ON HARDWARE: no 5503 device or capture exists in this
 * tree. All constants (firmware versions, PSK flags/hash, config
 * blob, FDT payloads, get-image payload) are carried over from the
 * original driver unmodified. Opt-in only
 * (-Ddrivers=...,goodix5503), not in default_drivers.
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

#include "goodix5503-profile.h"
