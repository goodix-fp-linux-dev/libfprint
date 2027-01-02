// SPDX-License-Identifier: LGPL-2.1-or-later
/*
 * Shared ChicagoHS matcher base for libfprint.
 *
 * UNVALIDATED ON HARDWARE: no 5125 (or 51C0) device or capture exists in
 * this tree. Synthetic tests only.
 *
 * This file is a thin facade over the native ChicagoHS backend vendored
 * in this directory, ported from
 * https://github.com/berkekbgz/libfprint-goodix-spi (lib/goodix/chicago/,
 * chip 0x2504, sensor type 12 "ChicagoHS", AlgoChicago.dll). The matcher
 * math (minutiae/feature extraction, correspondence, geometry, scoring,
 * enrollment) is the upstream implementation, not re-derived here.
 *
 * The facade deliberately does NOT use the upstream
 * goodix_chicago_runtime_* print-data layer: that layer requires a
 * sensor-bound 0x224b0 calibration payload and a 16-byte sensor id.
 * Instead it builds a preprocessor from a calibration payload generated
 * from the caller's no-finger ImageBase (the upstream first-run path,
 * goodix_chicago_calibration_generate), so callers supply only raw
 * 12-bit frames. Enrolled templates are the upstream packed
 * GoodixChicagoEnrollment blob; probe state is an opaque
 * GoodixChicagoProbe holding a single-subtemplate view.
 *
 * Score semantics: the upstream type-24 scheduler returns a signed
 * score in [-8, 100]; positive values are matches. goodix_chicago_match()
 * normalises that to a 0..1 double (score / 100.0 for positive scores,
 * 0.0 otherwise) so callers do not need to know the signed scale.
 *
 * Copyright (C) 2026 Elvin Starry (facade; backend as upstream)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#pragma once

#include <glib.h>

#include "goodix-chicago-calibration.h"
#include "goodix-chicago-enrollment.h"
#include "goodix-chicago-preprocess.h"

G_BEGIN_DECLS

/* A prepared probe: one extracted subtemplate view. Opaque to callers;
 * freed with goodix_chicago_probe_free(). */
typedef struct _GoodixChicagoProbe GoodixChicagoProbe;

/* Create a preprocessor from a no-finger ImageBase (5120 12-bit samples).
 * The calibration payload is generated from the ImageBase with the
 * upstream first-run generator. Returns NULL on failure. */
GoodixChicagoPreprocessor *goodix_chicago_new_preprocessor (
  const guint16 image_base[GOODIX_CHICAGO_PIXELS],
  GError       **error);

/* Prepare a probe from one raw 12-bit frame. Returns NULL (and sets
 * @error) when the frame is poor / yields no features. */
GoodixChicagoProbe *goodix_chicago_prepare_probe (
  GoodixChicagoPreprocessor *preprocessor,
  const guint16             raw[GOODIX_CHICAGO_PIXELS],
  GError                   **error);

void goodix_chicago_probe_free (GoodixChicagoProbe *probe);

/* Enroll one prepared probe into @enrollment (created with
 * goodix_chicago_enrollment_new()). The first call must be
 * goodix_chicago_enroll_first(); later calls goodix_chicago_enroll_next().
 * Returns FALSE (and sets @error) on failure. */
gboolean goodix_chicago_enroll_first (
  GoodixChicagoEnrollment *enrollment,
  GoodixChicagoProbe      *probe,
  GError                  **error);

gboolean goodix_chicago_enroll_next (
  GoodixChicagoEnrollment *enrollment,
  GoodixChicagoProbe      *probe,
  GError                  **error);

/* Match @probe against a packed gallery (from
 * goodix_chicago_enrollment_pack()). Returns a score in [0.0, 1.0]:
 * 1.0 for an identical template, 0.0 for a non-match. Returns -1.0
 * (and sets @error) when the gallery is empty, invalid, or the probe
 * is NULL. A positive score means accept under the upstream
 * selector threshold 207 (GOODIX_CHICAGO_RUNTIME_SELECTOR_THRESHOLD). */
gdouble goodix_chicago_match (
  GoodixChicagoEnrollment   *gallery,
  GoodixChicagoProbe        *probe,
  GError                    **error);

/* Accept threshold on the normalised score: upstream scores are
 * capped at 100 and a match requires a positive (accepted) score. */
#define GOODIX_CHICAGO_MATCH_THRESHOLD 0.01

G_END_DECLS
