/*
 * Shared scalar quality-gate core for Goodix TLS drivers.
 *
 * Logistic gate over 5-6 statistics already computed by the image
 * pipeline (see docs/goodix-tls-unification/nn-quality-gate-design.md).
 * This is a bad-frame rejector / presence refiner only: it must never
 * change matching, thresholds, or MAD rules. With the compile-time
 * flag off (the default), no driver calls these functions.
 *
 * Feature order is pinned (NN_GATE_FEATURES_V1):
 *   0 mean, 1 active_fraction (threshold 24), 2 p95_minus_p5,
 *   3 stddev, 4 hf_energy, 5 mad_vs_prev (keep only; 0 for presence).
 *
 * The model is a static table generated offline from synthetic,
 * finger-free data only. UNVALIDATED on hardware: do not enable by
 * default until a hardware owner validates false-drop/false-keep
 * rates against the current scalar gates.
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#pragma once

#include <glib.h>

#define GOODIX_TLS_NNGATE_N_FEATURES 6

typedef struct
{
  gdouble mean;
  gdouble active_fraction;
  gdouble p95_minus_p5;
  gdouble stddev;
  gdouble hf_energy;
  gdouble mad_vs_prev;
} GoodixTlsNNGateFeatures;

typedef struct
{
  const gdouble *mu;    /* [n] */
  const gdouble *sd;    /* [n] */
  const gdouble *w;     /* [n] */
  gdouble        bias;
  guint          n;     /* 5 (presence) or 6 (keep) */
} GoodixTlsNNGateModel;

/* Extract the 5 presence features from an 8-bit stripe (row-major).
 * mad_vs_prev is set to 0.0 (undefined before the first kept stripe). */
void goodix_tls_nngate_features_presence (const guint8 *stripe,
                                          guint         width,
                                          guint         height,
                                          GoodixTlsNNGateFeatures *out);

/* Extract the 6 keep features from an 8-bit stripe, scoring
 * mad_vs_prev against the previously kept stripe (may be NULL). */
void goodix_tls_nngate_features_keep (const guint8 *stripe,
                                      const guint8 *prev_stripe,
                                      guint         width,
                                      guint         height,
                                      GoodixTlsNNGateFeatures *out);

/* Logistic score: standardise, dot with w, add bias. */
gdouble goodix_tls_nngate_score (const GoodixTlsNNGateModel *model,
                                 const GoodixTlsNNGateFeatures *features);

/* Score >= 0 -> TRUE. */
gboolean goodix_tls_nngate_predict (const GoodixTlsNNGateModel *model,
                                    const GoodixTlsNNGateFeatures *features);

/* Spike presence model (synthetic-only fit, seed 22194). UNVALIDATED. */
extern const GoodixTlsNNGateModel GOODIX_TLS_NNGATE_PRESENCE_MODEL;
/* Spike keep model (synthetic-only fit, seed 22194, 6 features).
 * MAD-dominated by construction; the gate only vetoes what the MAD
 * rule already kept. UNVALIDATED on hardware. */
extern const GoodixTlsNNGateModel GOODIX_TLS_NNGATE_KEEP_MODEL;
