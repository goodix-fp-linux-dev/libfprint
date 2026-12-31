/*
 * Goodix 27c6:55b4 / 27c6:55a4 (55x4 family) driver — header.
 *
 * Code-only port of the community goodixtls55x4 driver
 * (vyrm1n-55a2/libfprint/drivers/goodixtls/goodix55x4.{c,h}, fork of
 * goodix-fp-linux-dev/libfprint) onto the shared goodix-tls-* cores.
 * The original socketpair/pthread/blocking-SSL_read base class
 * (FpiDeviceGoodixTls) is replaced by the 55a2 SSM + memory-BIO
 * session pump. The image pipeline is the fork's own swipe logic
 * (56x176 decode, background abs-diff, >>4 crop, 4-channel FPN +
 * p10/p90, transposed 168x48 stripes, MAD>=22 keep, edge-to-edge
 * stack), validated only by synthetic golden tests — no 55x4 hardware
 * has been available, so this driver is opt-in only
 * (-Ddrivers=...,goodix55x4) and not in default_drivers.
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

#include "goodix55x4-profile.h"
