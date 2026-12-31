/*
 * Goodix host-TLS sensors - shared best-of-N burst selector.
 *
 * See goodix-tls-bestofn.h. The helper is deliberately tiny: it only
 * compares caller-supplied scores and owns the held image.
 *
 * Copyright (C) 2026 The libfprint Goodix contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "goodix-tls-bestofn.h"

#include "fpi-log.h"

#define FP_COMPONENT "goodix-bestofn"

void
goodix_tls_bestofn_init (GoodixTlsBestOfN  *self,
                         guint              n_frames,
                         GoodixTlsBestOfNScoreFn score_fn,
                         gpointer           user_data)
{
  g_return_if_fail (self != NULL);

  self->n_frames = MAX (n_frames, 1);
  self->score_fn = score_fn;
  self->user_data = user_data;
  self->best_img = NULL;
  self->offered = 0;
  self->best_score = 0;
  self->last_score = 0;
  self->best_frame_no = 0;
}

void
goodix_tls_bestofn_reset (GoodixTlsBestOfN *self)
{
  g_return_if_fail (self != NULL);

  g_clear_object (&self->best_img);
  self->offered = 0;
  self->best_score = 0;
  self->last_score = 0;
  self->best_frame_no = 0;
}

gboolean
goodix_tls_bestofn_need_more (const GoodixTlsBestOfN *self)
{
  g_return_val_if_fail (self != NULL, FALSE);
  return self->offered < self->n_frames;
}

guint
goodix_tls_bestofn_remaining (const GoodixTlsBestOfN *self)
{
  g_return_val_if_fail (self != NULL, 0);
  return self->offered < self->n_frames
             ? self->n_frames - self->offered : 0;
}

guint
goodix_tls_bestofn_last_score (const GoodixTlsBestOfN *self)
{
  g_return_val_if_fail (self != NULL, 0);
  return self->last_score;
}

gboolean
goodix_tls_bestofn_offer (GoodixTlsBestOfN *self, FpImage *img)
{
  guint score = 0;

  g_return_val_if_fail (self != NULL, FALSE);

  if (self->offered >= self->n_frames)
    {
      g_clear_object (&img);
      return FALSE;
    }

  self->offered++;
  if (img != NULL && self->score_fn != NULL)
    score = self->score_fn (img, self->user_data);
  self->last_score = score;

  /* Keep only a strictly better image: ties keep the first. A NULL
   * offer counts toward the burst but can never become the best. */
  if (img != NULL &&
      (self->best_img == NULL || score > self->best_score))
    {
      g_clear_object (&self->best_img);
      self->best_img = img;
      self->best_score = score;
      self->best_frame_no = self->offered;
      fp_dbg ("bestofn: frame %u/%u kept (score %u)",
              self->offered, self->n_frames, score);
      return TRUE;
    }

  fp_dbg ("bestofn: frame %u/%u dropped (score %u, best %u)",
          self->offered, self->n_frames, score, self->best_score);
  g_clear_object (&img);
  return FALSE;
}

FpImage *
goodix_tls_bestofn_claim (GoodixTlsBestOfN *self)
{
  FpImage *img;

  g_return_val_if_fail (self != NULL, NULL);

  img = self->best_img;
  self->best_img = NULL;
  self->best_score = 0;
  self->best_frame_no = 0;
  return img;
}
