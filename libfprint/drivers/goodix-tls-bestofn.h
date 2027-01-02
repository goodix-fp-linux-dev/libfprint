/*
 * Goodix host-TLS sensors - shared best-of-N burst selector.
 *
 * A small, driver-agnostic state machine: the caller captures and
 * processes frames, hands each finished FpImage to
 * goodix_tls_bestofn_offer(), and the helper keeps the best-scoring
 * one for the burst. The caller supplies the quality score (e.g.
 * minutiae count for goodix5e0a, mean-absolute-difference against the
 * previous frame for goodix511); the helper only selects. No GObject,
 * no device state, no base-class changes.
 *
 * Copyright (C) 2026 The libfprint Goodix contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#pragma once

#include <glib.h>

#include "fp-image.h"

G_BEGIN_DECLS

/* Quality score for one offered image: higher is better. Called
 * exactly once per non-NULL offer, in offer order. May be NULL, in
 * which case every image scores 0 and the first offered wins. */
typedef guint (*GoodixTlsBestOfNScoreFn) (FpImage *img, gpointer user_data);

typedef struct
{
  guint n_frames;        /* Burst length (>= 1). */
  guint offered;         /* Offers accepted so far this burst. */
  guint best_score;      /* Score of the currently held image. */
  guint last_score;      /* Score of the most recent non-NULL offer. */
  guint best_frame_no;   /* 1-based offer index of the held image. */
  FpImage *best_img;     /* Held image (owned by the helper) or NULL. */
  GoodixTlsBestOfNScoreFn score_fn;
  gpointer user_data;
} GoodixTlsBestOfN;

/* Initialise @self for bursts of @n_frames (0 clamps to 1). Stores
 * @score_fn/@user_data; resets all burst state. */
void goodix_tls_bestofn_init (GoodixTlsBestOfN *self,
                              guint              n_frames,
                              GoodixTlsBestOfNScoreFn score_fn,
                              gpointer           user_data);

/* Offer a processed image (ownership is taken). Scores it and keeps
 * it if it beats the held image (strictly greater; ties keep the
 * first). Returns TRUE if @img was kept as the new best, FALSE if it
 * was dropped (and unrefed). A NULL @img counts toward the burst but
 * never becomes the best. Offers beyond the burst length are dropped
 * and unrefed. */
gboolean goodix_tls_bestofn_offer (GoodixTlsBestOfN *self, FpImage *img);

/* TRUE while more offers are needed to complete the burst. */
gboolean goodix_tls_bestofn_need_more (const GoodixTlsBestOfN *self);

/* Offers still needed to complete the burst (0 once full). */
guint goodix_tls_bestofn_remaining (const GoodixTlsBestOfN *self);

/* Score of the most recent non-NULL offer (0 if none / for NULL). */
guint goodix_tls_bestofn_last_score (const GoodixTlsBestOfN *self);

/* Take the held best image (ownership passes to the caller), or NULL
 * if no image was kept. Does not reset the burst counters; call
 * goodix_tls_bestofn_reset() to start a new burst. */
FpImage *goodix_tls_bestofn_claim (GoodixTlsBestOfN *self);

/* Drop the held image (if any) and clear all burst counters, keeping
 * the configured @n_frames/score_fn/user_data for the next burst. */
void goodix_tls_bestofn_reset (GoodixTlsBestOfN *self);

G_END_DECLS
