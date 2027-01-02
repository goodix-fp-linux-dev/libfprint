/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Unit tests for the unified Goodix touch matcher (goodix-touch). */

#include <glib.h>
#include <math.h>
#include <string.h>

#include "drivers/goodix-touch/goodix-touch.h"

static void
synth_finger (guint8 *buf, guint w, guint h, gdouble phase_seed,
              gdouble dx, gdouble dy, gdouble rot_rad, gdouble scale,
              gdouble bright_shift, gdouble noise_std, guint32 rng_seed)
{
  GRand *rng = g_rand_new_with_seed (rng_seed);
  gdouble cx = w * 0.5, cy = h * 0.5;
  gdouble cs = cos (rot_rad), sn = sin (rot_rad);

  for (guint y = 0; y < h; y++)
    for (guint x = 0; x < w; x++)
      {
        gdouble u = (x - cx - dx) / scale;
        gdouble v = (y - cy - dy) / scale;
        gdouble rx = cs * u + sn * v;
        gdouble ry = -sn * u + cs * v;
        gdouble r = hypot (rx + 12.0 * sin (phase_seed),
                           ry + 8.0 * cos (phase_seed * 1.7));
        gdouble ang = atan2 (ry, rx);
        gdouble wv = sin (0.72 * r + 1.8 * sin (ang * 2.0 + phase_seed) +
                          0.08 * rx * cos (phase_seed));
        gdouble wv2 = sin (0.65 * (rx * cos (phase_seed * 0.5) +
                                   ry * sin (phase_seed * 0.5)) +
                           0.01 * r * r);
        gdouble val = 128.0 + 75.0 * (0.7 * wv + 0.3 * wv2) + bright_shift;
        gdouble n = (g_rand_double (rng) - 0.5) * 2.0 * noise_std;
        buf[(gsize) y * w + x] = (guint8) CLAMP (lrint (val + n), 16, 248);
      }

  g_rand_free (rng);
}

static void
check_profile_geometry (const GoodixTouchProfile *prof,
                        const GoodixTouchProfile *other_prof,
                        gboolean                  check_impostor_zero)
{
  GoodixTouchOptions opts = goodix_touch_default_options ();
  guint w = prof->width, h = prof->height;
  g_autofree guint8 *enr = g_malloc ((gsize) w * h);
  g_autofree guint8 *s_shift = g_malloc ((gsize) w * h);
  g_autofree guint8 *s_rot = g_malloc ((gsize) w * h);
  g_autofree guint8 *s_flip = g_malloc ((gsize) w * h);
  g_autofree guint8 *s_stretch = g_malloc ((gsize) w * h);
  g_autofree guint8 *imp = g_malloc ((gsize) w * h);
  g_autoptr(GoodixTouchTemplate) tpl = NULL;
  g_autoptr(GoodixTouchTemplate) unp = NULL;
  g_autoptr(GoodixTouchProbe) pe = NULL;
  g_autoptr(GBytes) packed = NULL;
  g_autoptr(GBytes) bad_bytes = NULL;
  g_autoptr(GError) err = NULL;
  GoodixTouchEnrollResult dup_r;
  gsize plen = 0;
  const guint8 *pdata;
  g_autofree guint8 *bad = NULL;

  g_assert_nonnull (goodix_touch_profile_by_id (prof->profile_id));
  g_assert_true (goodix_touch_profile_by_id (prof->profile_id)->profile_id ==
                 prof->profile_id);

  synth_finger (enr, w, h, 0.3, 0.0, 0.0, 0.0, 1.0, 0.0, 6.0, 1);
  synth_finger (s_shift, w, h, 0.3, 7.0, -5.0, 0.0, 1.0, -25.0, 10.0, 2);
  synth_finger (s_rot, w, h, 0.3, 3.0, 2.0, 0.24, 1.0, 15.0, 10.0, 3);
  synth_finger (s_flip, w, h, 0.3, -2.0, 1.0, G_PI + 0.08, 1.0, 0.0, 10.0, 4);
  synth_finger (s_stretch, w, h, 0.3, 2.0, -2.0, 0.06, 1.05, 10.0, 10.0, 5);
  synth_finger (imp, w, h, 2.7, 0.0, 0.0, 0.0, 1.0, 0.0, 10.0, 6);

  tpl = goodix_touch_template_new (prof, &opts);
  pe = goodix_touch_extract_probe_u8 (prof, &opts, enr, &err);
  g_assert_no_error (err);
  g_assert_cmpuint (goodix_touch_probe_feature_count (pe), >=, 16);
  g_assert_true (goodix_touch_template_add_probe (tpl, pe, FALSE, NULL));

  /* Duplicate guard rejects identical press when requested. */
  g_assert_false (goodix_touch_template_add_probe (tpl, pe, TRUE, &dup_r));
  g_assert_true (dup_r.is_duplicate);

  /* GXTCH01 pack / unpack (incl. auto profile lookup with NULL expected_profile). */
  packed = goodix_touch_template_pack (tpl, &err);
  g_assert_no_error (err);
  unp = goodix_touch_template_unpack (packed, NULL, &err);
  g_assert_no_error (err);
  g_assert_cmpuint (goodix_touch_template_count (unp), ==, 1);

  /* Corrupt 1 byte -> must fail CRC. */
  pdata = g_bytes_get_data (packed, &plen);
  bad = g_malloc (plen);
  memcpy (bad, pdata, plen);
  bad[plen / 2] ^= 0x01;
  bad_bytes = g_bytes_new (bad, plen);
  g_assert_null (goodix_touch_template_unpack (bad_bytes, prof, &err));
  g_clear_error (&err);

  /* Wrong expected profile -> must fail. */
  g_assert_null (goodix_touch_template_unpack (packed, other_prof, &err));
  g_clear_error (&err);

  /* Genuine transforms must match. */
  const guint8 *gen_cases[4] = { s_shift, s_rot, s_flip, s_stretch };
  for (guint i = 0; i < 4; i++)
    {
      g_autoptr(GoodixTouchProbe) p =
        goodix_touch_extract_probe_u8 (prof, &opts, gen_cases[i], NULL);
      GoodixTouchMatchDetail d;
      g_assert_true (goodix_touch_template_match (unp, &opts, p, &d));
    }

  /* Distinct synthetic finger must be rejected. */
  {
    g_autoptr(GoodixTouchProbe) p =
      goodix_touch_extract_probe_u8 (prof, &opts, imp, NULL);
    GoodixTouchMatchDetail d;
    g_assert_false (goodix_touch_template_match (unp, &opts, p, &d));
    if (check_impostor_zero)
      g_assert_cmpfloat (d.score, ==, 0.0);
  }
}

static void
test_profiles_and_match (void)
{
  check_profile_geometry (&GOODIX_TOUCH_PROFILE_55A2, &GOODIX_TOUCH_PROFILE_5125, TRUE);
  check_profile_geometry (&GOODIX_TOUCH_PROFILE_55X4, &GOODIX_TOUCH_PROFILE_55A2, TRUE);
  check_profile_geometry (&GOODIX_TOUCH_PROFILE_5F10, &GOODIX_TOUCH_PROFILE_55A2, FALSE);
  check_profile_geometry (&GOODIX_TOUCH_PROFILE_533C, &GOODIX_TOUCH_PROFILE_511, TRUE);
  check_profile_geometry (&GOODIX_TOUCH_PROFILE_5125, &GOODIX_TOUCH_PROFILE_511, TRUE);
  check_profile_geometry (&GOODIX_TOUCH_PROFILE_511,  &GOODIX_TOUCH_PROFILE_5125, TRUE);
}

static void
test_probe_pack_helper (void)
{
  GoodixTouchOptions opts = goodix_touch_default_options ();
  g_autofree guint8 *img = g_malloc (168 * 48);
  g_autoptr(GoodixTouchProbe) probe = NULL;
  g_autoptr(GBytes) packed = NULL;
  g_autoptr(GoodixTouchTemplate) tpl = NULL;
  g_autoptr(GError) err = NULL;
  GoodixTouchMatchDetail d;

  synth_finger (img, 168, 48, 0.7, 0.0, 0.0, 0.0, 1.0, 0.0, 6.0, 7);
  probe = goodix_touch_extract_probe_u8 (&GOODIX_TOUCH_PROFILE_55A2, &opts, img, &err);
  g_assert_no_error (err);
  packed = goodix_touch_probe_pack (&GOODIX_TOUCH_PROFILE_55A2, &opts, probe, &err);
  g_assert_no_error (err);
  tpl = goodix_touch_template_unpack (packed, NULL, &err);
  g_assert_no_error (err);
  g_assert_true (goodix_touch_template_match_tpl (&opts, tpl, tpl, &d));
  g_assert_cmpfloat (d.score, >=, 0.9);
}

static void
test_flat_frame (void)
{
  GoodixTouchOptions opts = goodix_touch_default_options ();
  g_autofree guint8 *flat = g_malloc (80 * 64);
  g_autoptr(GoodixTouchProbe) probe = NULL;
  g_autoptr(GError) err = NULL;

  memset (flat, 128, 80 * 64);
  probe = goodix_touch_extract_probe_u8 (&GOODIX_TOUCH_PROFILE_5125, &opts, flat, &err);
  g_assert_no_error (err);
  g_assert_cmpuint (goodix_touch_probe_feature_count (probe), ==, 0);
}

int
main (int argc, char *argv[])
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/goodix-touch/profiles-and-match", test_profiles_and_match);
  g_test_add_func ("/goodix-touch/probe-pack-helper", test_probe_pack_helper);
  g_test_add_func ("/goodix-touch/flat-frame", test_flat_frame);
  return g_test_run ();
}
