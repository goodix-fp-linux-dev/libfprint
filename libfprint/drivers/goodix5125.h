/*
 * Goodix 27c6:5125 (APP12509) driver — header.
 *
 * Port of sorguido/goodix-27c6-5125 (main, libfprint-driver/)
 * onto the shared goodix-tls-* cores. FpImageDevice, press scan
 * type; ChicagoHS matching (12 enroll stages) upstream — this port
 * uses SIGFM under -Dsigfm=enabled, NBIS otherwise (21 stages).
 * PSK is host-paired (key file); CONFIG90 is OTP-derived.
 * UNVALIDATED ON HARDWARE. Opt-in only.
 */

#pragma once

#include <glib.h>

#include "goodix5125-profile.h"
