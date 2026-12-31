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
