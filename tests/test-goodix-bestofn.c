/*
 * goodix-tls-bestofn unit tests: burst selection semantics with
 * synthetic FpImages and a fill-value score function.
 *
 * Copyright (C) 2026 The libfprint Goodix contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <glib.h>

#include "drivers/goodix-tls-bestofn.h"
#include "drivers/goodix-tls-image.h"
#include "fp-image.h"
#include "fpi-image.h"

/* Synthetic image filled uniformly with @value; score = first byte. */
static FpImage *
synthetic_image (guint value)
{
  FpImage *img = fp_image_new (4, 4);

  for (guint i = 0; i < 16; i++)
    img->data[i] = (guint8) value;
  return img;
}

/* Synthetic image scored by pixel 0; pixel 1 tags the offer order. */
static FpImage *
tagged_image (guint score, guint tag)
{
  FpImage *img = synthetic_image (score);

  img->data[1] = (guint8) tag;
  return img;
}

static guint
fill_score (FpImage *img, gpointer user_data)
{
  (void) user_data;
  return img->data[0];
}

static void
test_best_picked (void)
{
  GoodixTlsBestOfN bon;
  FpImage *img;

  goodix_tls_bestofn_init (&bon, 3, fill_score, NULL);
  g_assert_true (goodix_tls_bestofn_need_more (&bon));
  g_assert_cmpuint (goodix_tls_bestofn_remaining (&bon), ==, 3);

  g_assert_true (goodix_tls_bestofn_offer (&bon, synthetic_image (10)));
  g_assert_cmpuint (goodix_tls_bestofn_remaining (&bon), ==, 2);
  g_assert_cmpuint (goodix_tls_bestofn_last_score (&bon), ==, 10);

  g_assert_true (goodix_tls_bestofn_offer (&bon, synthetic_image (30)));
  g_assert_cmpuint (goodix_tls_bestofn_remaining (&bon), ==, 1);

  g_assert_false (goodix_tls_bestofn_offer (&bon, synthetic_image (20)));
  g_assert_cmpuint (goodix_tls_bestofn_remaining (&bon), ==, 0);
  g_assert_false (goodix_tls_bestofn_need_more (&bon));

  img = goodix_tls_bestofn_claim (&bon);
  g_assert_nonnull (img);
  g_assert_cmpuint (img->data[0], ==, 30);
  g_object_unref (img);
  g_assert_null (goodix_tls_bestofn_claim (&bon));
}

static void
test_tie_keeps_first (void)
{
  GoodixTlsBestOfN bon;
  FpImage *img;

  goodix_tls_bestofn_init (&bon, 3, fill_score, NULL);
  g_assert_true (goodix_tls_bestofn_offer (&bon, tagged_image (30, 1)));
  g_assert_false (goodix_tls_bestofn_offer (&bon, tagged_image (30, 2)));
  g_assert_false (goodix_tls_bestofn_offer (&bon, tagged_image (25, 3)));
  img = goodix_tls_bestofn_claim (&bon);
  g_assert_nonnull (img);
  /* The first 30 (tag 1) was kept, not the equal-score second offer. */
  g_assert_cmpuint (img->data[0], ==, 30);
  g_assert_cmpuint (img->data[1], ==, 1);
  g_object_unref (img);
}

static void
test_need_more_sequence (void)
{
  GoodixTlsBestOfN bon;

  goodix_tls_bestofn_init (&bon, 3, fill_score, NULL);
  g_assert_cmpuint (goodix_tls_bestofn_remaining (&bon), ==, 3);
  g_assert_true (goodix_tls_bestofn_need_more (&bon));
  goodix_tls_bestofn_offer (&bon, synthetic_image (1));
  g_assert_cmpuint (goodix_tls_bestofn_remaining (&bon), ==, 2);
  g_assert_true (goodix_tls_bestofn_need_more (&bon));
  goodix_tls_bestofn_offer (&bon, synthetic_image (1));
  g_assert_cmpuint (goodix_tls_bestofn_remaining (&bon), ==, 1);
  g_assert_true (goodix_tls_bestofn_need_more (&bon));
  goodix_tls_bestofn_offer (&bon, synthetic_image (1));
  g_assert_cmpuint (goodix_tls_bestofn_remaining (&bon), ==, 0);
  g_assert_false (goodix_tls_bestofn_need_more (&bon));
  /* Extra offers beyond the burst are dropped and unrefed. */
  g_assert_false (goodix_tls_bestofn_offer (&bon, synthetic_image (99)));
  g_assert_cmpuint (goodix_tls_bestofn_remaining (&bon), ==, 0);
  g_object_unref (goodix_tls_bestofn_claim (&bon));
}

static void
test_reset_clears (void)
{
  GoodixTlsBestOfN bon;
  FpImage *img;

  goodix_tls_bestofn_init (&bon, 3, fill_score, NULL);
  g_assert_true (goodix_tls_bestofn_offer (&bon, synthetic_image (42)));
  goodix_tls_bestofn_reset (&bon);
  g_assert_cmpuint (goodix_tls_bestofn_remaining (&bon), ==, 3);
  g_assert_cmpuint (goodix_tls_bestofn_last_score (&bon), ==, 0);
  g_assert_null (goodix_tls_bestofn_claim (&bon));

  /* Burst is usable again after reset. */
  g_assert_true (goodix_tls_bestofn_offer (&bon, synthetic_image (7)));
  img = goodix_tls_bestofn_claim (&bon);
  g_assert_nonnull (img);
  g_assert_cmpuint (img->data[0], ==, 7);
  g_object_unref (img);
}

static void
test_null_offer_counts (void)
{
  GoodixTlsBestOfN bon;

  goodix_tls_bestofn_init (&bon, 2, fill_score, NULL);
  goodix_tls_bestofn_offer (&bon, NULL);
  g_assert_cmpuint (goodix_tls_bestofn_remaining (&bon), ==, 1);
  g_assert_cmpuint (goodix_tls_bestofn_last_score (&bon), ==, 0);
  g_assert_null (goodix_tls_bestofn_claim (&bon));

  /* A NULL-only burst claims nothing; a later real offer wins. */
  goodix_tls_bestofn_reset (&bon);
  goodix_tls_bestofn_offer (&bon, NULL);
  g_assert_true (goodix_tls_bestofn_offer (&bon, synthetic_image (5)));
  g_object_unref (goodix_tls_bestofn_claim (&bon));
}

static void
test_no_score_fn_keeps_first (void)
{
  GoodixTlsBestOfN bon;
  FpImage *img;

  goodix_tls_bestofn_init (&bon, 2, NULL, NULL);
  g_assert_true (goodix_tls_bestofn_offer (&bon, synthetic_image (11)));
  g_assert_false (goodix_tls_bestofn_offer (&bon, synthetic_image (99)));
  img = goodix_tls_bestofn_claim (&bon);
  g_assert_nonnull (img);
  g_assert_cmpuint (img->data[0], ==, 11);
  g_object_unref (img);
}

static void
test_single_frame_burst (void)
{
  GoodixTlsBestOfN bon;
  FpImage *img;

  goodix_tls_bestofn_init (&bon, 1, fill_score, NULL);
  g_assert_true (goodix_tls_bestofn_need_more (&bon));
  g_assert_true (goodix_tls_bestofn_offer (&bon, synthetic_image (3)));
  g_assert_false (goodix_tls_bestofn_need_more (&bon));
  img = goodix_tls_bestofn_claim (&bon);
  g_assert_nonnull (img);
  g_assert_cmpuint (img->data[0], ==, 3);
  g_object_unref (img);

  /* n_frames 0 clamps to 1. */
  goodix_tls_bestofn_init (&bon, 0, fill_score, NULL);
  g_assert_cmpuint (goodix_tls_bestofn_remaining (&bon), ==, 1);
  goodix_tls_bestofn_reset (&bon);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/goodix-bestofn/best-picked", test_best_picked);
  g_test_add_func ("/goodix-bestofn/tie-keeps-first", test_tie_keeps_first);
  g_test_add_func ("/goodix-bestofn/need-more-sequence",
                   test_need_more_sequence);
  g_test_add_func ("/goodix-bestofn/reset-clears", test_reset_clears);
  g_test_add_func ("/goodix-bestofn/null-offer-counts",
                   test_null_offer_counts);
  g_test_add_func ("/goodix-bestofn/no-score-fn-keeps-first",
                   test_no_score_fn_keeps_first);
  g_test_add_func ("/goodix-bestofn/single-frame-burst",
                   test_single_frame_burst);
  return g_test_run ();
}
