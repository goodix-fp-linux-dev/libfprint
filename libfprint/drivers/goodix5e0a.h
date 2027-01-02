/*
 * Goodix 27c6:5e0a (GM168SEC) driver — header.
 *
 * Port of the community goodixtls5e0a driver (PR #42, jitendradara12)
 * onto the shared goodix-tls-* cores, following the goodix55x4
 * template. The original socketpair/pthread base class
 * (FpiDeviceGoodixTls5xx) is replaced by the 55a2-style SSM +
 * memory-BIO session pump.
 *
 * UNVALIDATED ON HARDWARE: no 5e0a device or capture exists in this
 * tree; constants are carried over from PR #42 unmodified. Opt-in
 * only (-Ddrivers=...,goodix5e0a), not in default_drivers.
 *
 * Copyright (C) 2026 The libfprint Goodix 5e0a contributors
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

#include "goodix5e0a-profile.h"
