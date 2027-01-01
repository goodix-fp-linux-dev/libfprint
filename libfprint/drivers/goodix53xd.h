/*
 * Goodix 27c6:538d / 27c6:521d driver.
 *
 * One FpImageDevice driver for both PIDs, selected by driver_data
 * (GOODIX53XD_PROFILE_538D / GOODIX53XD_PROFILE_521D). Ported from
 * lbssousa/libfprint branch goodix-538d-sigfm-gtls onto the shared
 * goodix-tls-* cores.
 *
 * UNVALIDATED ON HARDWARE.
 */

#pragma once

#include <glib-object.h>

G_DECLARE_FINAL_TYPE (FpiDeviceGoodix53xd, fpi_device_goodix53xd, FPI,
                      DEVICE_GOODIX53XD, FpImageDevice)
