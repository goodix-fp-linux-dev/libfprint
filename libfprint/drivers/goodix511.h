/*
 * Goodix 27c6:5110 / 27c6:5117 (511 family) driver — header.
 *
 * Code-only port of the community goodixtls511 driver
 * (survey-pr50/libfprint/drivers/goodixtls/goodix511.{c,h}, fork of
 * goodix-fp-linux-dev/libfprint) onto the shared goodix-tls-* cores.
 * The original socketpair/pthread/blocking-SSL_read base class
 * (FpiDeviceGoodixTls / GoodixTls5xx) is replaced by the 55x4-style
 * SSM + memory-BIO session pump. Both PIDs share one profile: the
 * survey lists them in a single id_table with no per-PID branching
 * (same config, PSK, firmware prefix, reset number and 88x80
 * geometry), so this driver claims both.
 *
 * UNVALIDATED ON HARDWARE: no 5110/5117 device or capture exists in
 * this tree. Reset number, firmware prefix, PSK flags, config and
 * FDT payloads are carried over from the survey unmodified; the
 * 511 scan flow (query MCU, fdt_mode, calibrate with fdt_up/nav_0,
 * fdt_down, one 0x20 capture, fdt_up) is the survey's. The TLS PSK
 * defaults to the all-zero key with a per-device key file via
 * GOODIX511_PSK_FILE (see goodix511.c). Opt-in only
 * (-Ddrivers=...,goodix511) and not in default_drivers.
 *
 * Opt-in LSQ flat-field mode: GOODIX511_LSQ_FLAT_FIELD
 * (goodix511-profile.h) defaults to 0, preserving the
 * calibration-subtraction + squash_frame_linear path. Set to 1 only
 * for hardware trials: process_frame then fits
 * frame ~= a * calibration_img + b with
 * goodix_tls_image_flat_field_fit() and crops the 8-bit residual.
 * Unvalidated on hardware — keep the default at 0 until a real
 * 5110/5117 device or capture validates the LSQ variant.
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

#include "goodix511-profile.h"
