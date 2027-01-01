// SPDX-License-Identifier: LGPL-2.1-or-later
/* Synthetic golden tests for the shared ChicagoHS matcher facade.
 * UNVALIDATED ON HARDWARE: no 5125/51C0 device or capture exists.
 * The frames below are deterministic sinusoid "ridge" patterns, not
 * real fingerprints. */

#include <gio/gio.h>
#include <glib.h>
#include <math.h>
#include <string.h>

#include "drivers/goodix-chicago/goodix-chicago.h"

#define PI_F 3.14159265358979323846

static void
make_frame (guint16 *raw, guint phase_x, guint phase_y, guint freq)
{
  for (guint y = 0; y < GOODIX_CHICAGO_IMAGE_HEIGHT; y++)
    for (guint x = 0; x < GOODIX_CHICAGO_IMAGE_WIDTH; x++)
      {
        gdouble v = 0.5 +
          0.5 * sin (2 * PI_F * ((gdouble) (x + phase_x) * freq / 8.0) +
                     0.35 * (gdouble) (y + phase_y) / 16.0);
        raw[y * GOODIX_CHICAGO_IMAGE_WIDTH + x] =
          (guint16) (2048.0 * (1.0 - v) + 0.5);
      }
}

static GoodixChicagoProbe *
prepare_or_fail (GoodixChicagoPreprocessor *pp, const guint16 *raw)
{
  GError *error = NULL;
  GoodixChicagoProbe *probe = goodix_chicago_prepare_probe (pp, raw, &error);
  g_assert_nonnull (probe);
  g_assert_no_error (error);
  return probe;
}

static void
test_enroll_match_identical (void)
{
  guint16 base[GOODIX_CHICAGO_PIXELS];
  for (guint i = 0; i < GOODIX_CHICAGO_PIXELS; i++)
    base[i] = 2048;
  guint16 frame[GOODIX_CHICAGO_PIXELS];
  GoodixChicagoPreprocessor *pp = NULL;
  GoodixChicagoEnrollment *gallery = NULL;
  GoodixChicagoProbe *probe = NULL;
  GError *error = NULL;
  gdouble score;

  pp = goodix_chicago_new_preprocessor (base, &error);
  g_assert_nonnull (pp);
  g_assert_no_error (error);

  /* First capture bootstraps the temporal/adaptive gain state
   * (upstream +0x4a000 first-capture path); discard it. */
  make_frame (frame, 0, 0, 1);
  {
    /* Bootstrap the temporal/adaptive gain state (upstream first-capture
     * path). The first capture may yield no features; discard it. */
    GError *warm_error = NULL;
    GoodixChicagoProbe *warm = goodix_chicago_prepare_probe (pp, frame,
                                                             &warm_error);
    g_clear_error (&warm_error);
    if (warm)
      goodix_chicago_probe_free (warm);
  }
  probe = prepare_or_fail (pp, frame);

  gallery = goodix_chicago_enrollment_new ();
  g_assert_true (goodix_chicago_enroll_first (gallery, probe, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (goodix_chicago_enrollment_get_count (gallery), ==, 1);

  score = goodix_chicago_match (gallery, probe, &error);
  g_assert_no_error (error);
  g_assert_cmpfloat (score, >=, GOODIX_CHICAGO_MATCH_THRESHOLD);
  g_assert_cmpfloat (score, <=, 1.0);

  goodix_chicago_probe_free (probe);
  goodix_chicago_enrollment_free (gallery);
  goodix_chicago_preprocessor_free (pp);
}

static void
test_match_unrelated_reject (void)
{
  guint16 base[GOODIX_CHICAGO_PIXELS];
  for (guint i = 0; i < GOODIX_CHICAGO_PIXELS; i++)
    base[i] = 2048;
  guint16 frame_a[GOODIX_CHICAGO_PIXELS];
  guint16 frame_b[GOODIX_CHICAGO_PIXELS];
  GoodixChicagoPreprocessor *pp = NULL;
  GoodixChicagoEnrollment *gallery = NULL;
  GoodixChicagoProbe *probe_a = NULL;
  GoodixChicagoProbe *probe_b = NULL;
  GError *error = NULL;
  gdouble score;

  pp = goodix_chicago_new_preprocessor (base, &error);
  g_assert_nonnull (pp);
  g_assert_no_error (error);

  make_frame (frame_a, 0, 0, 1);
  make_frame (frame_b, 37, 29, 3);
  {
    GError *warm_error = NULL;
    GoodixChicagoProbe *warm = goodix_chicago_prepare_probe (pp, frame_a,
                                                             &warm_error);
    g_clear_error (&warm_error);
    if (warm)
      goodix_chicago_probe_free (warm);
  }
  probe_a = prepare_or_fail (pp, frame_a);
  probe_b = prepare_or_fail (pp, frame_b);

  gallery = goodix_chicago_enrollment_new ();
  g_assert_true (goodix_chicago_enroll_first (gallery, probe_a, &error));
  g_assert_no_error (error);

  /* Identical frame must accept; unrelated frame must score below
   * the accept threshold (upstream returns 0 or a negative reason
   * mapped to 0.0 by the facade). */
  score = goodix_chicago_match (gallery, probe_b, &error);
  g_assert_no_error (error);
  g_assert_cmpfloat (score, <, GOODIX_CHICAGO_MATCH_THRESHOLD);

  goodix_chicago_probe_free (probe_a);
  goodix_chicago_probe_free (probe_b);
  goodix_chicago_enrollment_free (gallery);
  goodix_chicago_preprocessor_free (pp);
}

static void
test_empty_gallery_error (void)
{
  guint16 base[GOODIX_CHICAGO_PIXELS];
  for (guint i = 0; i < GOODIX_CHICAGO_PIXELS; i++)
    base[i] = 2048;
  guint16 frame[GOODIX_CHICAGO_PIXELS];
  GoodixChicagoPreprocessor *pp = NULL;
  GoodixChicagoEnrollment *gallery = NULL;
  GoodixChicagoProbe *probe = NULL;
  GError *error = NULL;
  gdouble score;

  pp = goodix_chicago_new_preprocessor (base, &error);
  g_assert_nonnull (pp);
  g_assert_no_error (error);

  /* First capture bootstraps the temporal/adaptive gain state
   * (upstream +0x4a000 first-capture path); discard it. */
  make_frame (frame, 0, 0, 1);
  {
    /* Bootstrap the temporal/adaptive gain state (upstream first-capture
     * path). The first capture may yield no features; discard it. */
    GError *warm_error = NULL;
    GoodixChicagoProbe *warm = goodix_chicago_prepare_probe (pp, frame,
                                                             &warm_error);
    g_clear_error (&warm_error);
    if (warm)
      goodix_chicago_probe_free (warm);
  }
  probe = prepare_or_fail (pp, frame);

  gallery = goodix_chicago_enrollment_new ();
  score = goodix_chicago_match (gallery, probe, &error);
  g_assert_cmpfloat (score, ==, -1.0);
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
  g_clear_error (&error);

  goodix_chicago_probe_free (probe);
  goodix_chicago_enrollment_free (gallery);
  goodix_chicago_preprocessor_free (pp);
}

static void
test_enroll_next_and_pack_roundtrip (void)
{
  guint16 base[GOODIX_CHICAGO_PIXELS];
  for (guint i = 0; i < GOODIX_CHICAGO_PIXELS; i++)
    base[i] = 2048;
  guint16 frame_a[GOODIX_CHICAGO_PIXELS];
  guint16 frame_b[GOODIX_CHICAGO_PIXELS];
  GoodixChicagoPreprocessor *pp = NULL;
  GoodixChicagoEnrollment *gallery = NULL;
  GoodixChicagoEnrollment *restored = NULL;
  GoodixChicagoProbe *probe_a = NULL;
  GoodixChicagoProbe *probe_b = NULL;
  g_autoptr(GBytes) packed = NULL;
  GError *error = NULL;
  gdouble score;

  pp = goodix_chicago_new_preprocessor (base, &error);
  g_assert_nonnull (pp);
  g_assert_no_error (error);

  make_frame (frame_a, 0, 0, 1);
  make_frame (frame_b, 5, 3, 1);
  {
    GError *warm_error = NULL;
    GoodixChicagoProbe *warm = goodix_chicago_prepare_probe (pp, frame_a,
                                                             &warm_error);
    g_clear_error (&warm_error);
    if (warm)
      goodix_chicago_probe_free (warm);
  }
  probe_a = prepare_or_fail (pp, frame_a);
  probe_b = prepare_or_fail (pp, frame_b);

  gallery = goodix_chicago_enrollment_new ();
  g_assert_true (goodix_chicago_enroll_first (gallery, probe_a, &error));
  g_assert_no_error (error);
  g_assert_true (goodix_chicago_enroll_next (gallery, probe_b, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (goodix_chicago_enrollment_get_count (gallery), ==, 2);

  packed = goodix_chicago_enrollment_pack (gallery, &error);
  g_assert_nonnull (packed);
  g_assert_no_error (error);
  restored = goodix_chicago_enrollment_unpack (
    g_bytes_get_data (packed, NULL), g_bytes_get_size (packed), &error);
  g_assert_nonnull (restored);
  g_assert_no_error (error);
  g_assert_cmpuint (goodix_chicago_enrollment_get_count (restored), ==, 2);

  score = goodix_chicago_match (restored, probe_a, &error);
  g_assert_no_error (error);
  g_assert_cmpfloat (score, >=, GOODIX_CHICAGO_MATCH_THRESHOLD);

  goodix_chicago_probe_free (probe_a);
  goodix_chicago_probe_free (probe_b);
  goodix_chicago_enrollment_free (restored);
  goodix_chicago_enrollment_free (gallery);
  goodix_chicago_preprocessor_free (pp);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/goodix-chicago/enroll-match-identical",
                   test_enroll_match_identical);
  g_test_add_func ("/goodix-chicago/match-unrelated-reject",
                   test_match_unrelated_reject);
  g_test_add_func ("/goodix-chicago/empty-gallery-error",
                   test_empty_gallery_error);
  g_test_add_func ("/goodix-chicago/enroll-next-pack-roundtrip",
                   test_enroll_next_and_pack_roundtrip);
  return g_test_run ();
}
