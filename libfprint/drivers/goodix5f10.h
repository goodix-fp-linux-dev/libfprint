/*
 * Goodix 27c6:5f10 (GF3206 "MilanG") driver - header.
 *
 * Port of the community goodixtls5f10 driver (PR #36) onto the
 * shared goodix-tls-* cores. The original FpImageDevice subclass
 * of the socketpair/pthread goodixtls5xx base is replaced by the
 * 511-style SSM + memory-BIO session pump.
 *
 * UNVALIDATED ON HARDWARE: no 5f10 device or capture exists in
 * this tree. All constants are carried over from PR #36.
 * Opt-in only.
 *
 * Copyright (C) 2021 Alexander Meiler, Matthieu CHARETTE, Natasha England-Elbro
 * Copyright (C) 2026 Elvin Starry (port)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#pragma once

#include <glib.h>

#include "goodix5f10-profile.h"
