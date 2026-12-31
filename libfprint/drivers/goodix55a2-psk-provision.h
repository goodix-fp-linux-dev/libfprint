/*
 * Goodix GF3206 (27c6:55a2) - PSK provisioning consent token.
 *
 * The standalone libusb tool (goodix55a2-psk-tool) and the in-driver
 * recovery path share the one-shot consent-token location and format
 * defined here. This header intentionally has no library dependencies so
 * the libusb-only tool can include it directly.
 *
 * Safety model: the driver never writes the sensor PSK on its own. A write
 * only happens after an administrator has explicitly armed this one-shot
 * request (through the consent-gated tool). The driver validates the token,
 * consumes (unlinks) it before writing, and only then runs the same preset
 * PSK write sequence as the standalone tool.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#pragma once

/*
 * fprintd ships StateDirectory=fprint (i.e. /var/lib/fprint), which is the
 * only persistent location the ProtectSystem=strict sandboxed daemon is
 * allowed to unlink files from. The root-run provisioning tool creates the
 * goodix55a2 subdirectory and request file there.
 */
#ifndef GOODIX55A2_FPRINT_STATE_DIR
#define GOODIX55A2_FPRINT_STATE_DIR "/var/lib/fprint"
#endif

#define GOODIX55A2_PSK_RESET_DIR \
    GOODIX55A2_FPRINT_STATE_DIR "/goodix55a2"

#define GOODIX55A2_PSK_RESET_REQUEST_PATH \
    GOODIX55A2_PSK_RESET_DIR "/reset-zero-psk.request"

/*
 * First non-comment line of a valid request file. A file that does not
 * contain this exact token is ignored, so stray or empty files can never
 * trigger a PSK write.
 */
#define GOODIX55A2_PSK_RESET_REQUEST_MAGIC \
    "GOODIX55A2_RESET_ZERO_PSK_REQUEST_V1"
