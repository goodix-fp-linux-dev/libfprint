/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Synthetic unit tests for the Goodix 55a2 enclave matcher.
 * Hardware validation against a real enroll/verify corpus is still required. */
#include <glib.h>
#include <math.h>
#include <string.h>
#include "drivers/goodix-enclave/goodix-enclave.h"

static void
test_blur_box (void)
{
  guint16 src[25], dst[25];
  for (guint i = 0; i < 25; i++) src[i] = 1000;
  goodix_enclave_blur (src, dst, 5, 5, 6);
  for (guint i = 0; i < 25; i++) g_assert_cmpint (dst[i], ==, 1000);
  for (guint i = 0; i < 25; i++) src[i] = 0;
  src[12] = 65535; /* centre impulse: type-6 box twice -> 65535/(3*3)=7281 */
  goodix_enclave_blur (src, dst, 5, 5, 6);
  g_assert_cmpint (dst[12], ==, 7281);
}

static void
test_blur_gauss (void)
{
  guint16 src[25], dst[25];
  for (guint i = 0; i < 25; i++) src[i] = 2048;
  goodix_enclave_blur (src, dst, 5, 5, 7);
  for (guint i = 0; i < 25; i++) g_assert_cmpint (dst[i], ==, 2048);
}

static void
test_atan2 (void)
{
  /* Axes (FUN_18004cdb0 / GEA 0xBC960: 0x3244 = pi, 0x1922 = pi/2 in Q12). */
  g_assert_cmpint (goodix_enclave_atan2 (0, 0), ==, 0x3244);
  g_assert_cmpint (goodix_enclave_atan2 (0, 1), ==, 0);
  g_assert_cmpint (goodix_enclave_atan2 (1, 0), ==, 0x1922);
  g_assert_cmpint (goodix_enclave_atan2 (-1, 0), ==, -0x1922);
  g_assert_cmpint (goodix_enclave_atan2 (0, -1), ==, 0x3244);

  /* Diagonals across all four quadrants (within +/- 8 Q12 ~ 0.1 deg). */
  const struct { gint32 y, x; } cases[] = {
    {  100,  100 }, {  100, -100 }, { -100, -100 }, { -100,  100 },
    {  100,  300 }, {  300,  100 }, { -100,  300 }, {  300, -100 },
  };
  for (guint i = 0; i < G_N_ELEMENTS (cases); i++) {
    gint32 got = goodix_enclave_atan2 (cases[i].y, cases[i].x);
    gint32 exp = (gint32)llround (atan2 ((gdouble)cases[i].y, (gdouble)cases[i].x) * 4096.0);
    g_assert_cmpint (ABS (got - exp), <=, 8);
  }
}

static void
test_quality (void)
{
  guint8 img[100];
  gint cov = -1;

  /* Flat images (dark or bright) must be rejected (matches GEA 0x92430). */
  memset (img, 0x10, sizeof img);
  g_assert_cmpint (goodix_enclave_quality (img, 10, 10, 0, &cov), ==, 1);
  g_assert_cmpint (cov, ==, 0);
  memset (img, 0x79, sizeof img);
  g_assert_cmpint (goodix_enclave_quality (img, 10, 10, 0, &cov), ==, 1);
  g_assert_cmpint (cov, ==, 0);
  memset (img, 0xff, sizeof img);
  g_assert_cmpint (goodix_enclave_quality (img, 10, 10, 0, &cov), ==, 1);
  g_assert_cmpint (cov, ==, 0);

  /* High-contrast image with all pixels > 0x78 except one dark pixel. */
  memset (img, 0xff, sizeof img);
  img[0] = 0x00;
  /* mode 0 bias -1: 99-1=98; cov = (((99<<16)/100)*100)>>16 = 98 */
  g_assert_cmpint (goodix_enclave_quality (img, 10, 10, 0, &cov), ==, 98);
  g_assert_cmpint (cov, ==, 98);
  /* mode (8<<3)=64 -> bias key 8 -> +3, clamped at 100 */
  g_assert_cmpint (goodix_enclave_quality (img, 10, 10, 64, &cov), ==, 100);
}

/* Synthetic fingerprint-like whorl/arch pattern with unique local geometry. */
static void
make_ridge_pattern (guint16 *raw, guint w, guint h, gint shift_x, gint shift_y,
                    gdouble cx, gdouble cy, gdouble freq, guint noise_seed)
{
  GRand *rng = noise_seed ? g_rand_new_with_seed (noise_seed) : NULL;
  for (guint y = 0; y < h; y++) {
    for (guint x = 0; x < w; x++) {
      gdouble dx = (gdouble)x - (cx + shift_x);
      gdouble dy = (gdouble)y - (cy + shift_y);
      gdouble r = sqrt (dx * dx + dy * dy);
      gdouble ang = atan2 (dy, dx);
      gdouble v = 0.5 + 0.5 * sin (r * freq + 1.8 * sin (3.0 * ang) + 0.09 * (x - shift_x));
      if (rng)
        v += g_rand_double_range (rng, -0.05, 0.05);
      if (v < 0.0) v = 0.0;
      if (v > 1.0) v = 1.0;
      raw[(gsize)y * w + x] = (guint16)(v * 4095.0 + 0.5);
    }
  }
  if (rng) g_rand_free (rng);
}

static void
make_random_frame (guint16 *raw, guint w, guint h, guint seed)
{
  GRand *rng = g_rand_new_with_seed (seed);
  for (gsize i = 0; i < (gsize)w * h; i++)
    raw[i] = (guint16)g_rand_int_range (rng, 0, 4096);
  g_rand_free (rng);
}

static void
test_features (void)
{
  const guint w = 176, h = 96;
  g_autofree guint16 *raw = g_new (guint16, (gsize)w * h);
  make_ridge_pattern (raw, w, h, 0, 0, 88.0, 48.0, 0.65, 0);

  GoodixEnclaveFeature feats[GOODIX_ENCLAVE_MAX_FEATURES];
  guint n = 0;
  GError *e = NULL;
  g_assert_true (goodix_enclave_extract_features (raw, w, h, feats, &n, &e));
  g_assert_no_error (e);
  g_assert_cmpuint (n, >=, 10);
  g_assert_cmpuint (n, <=, GOODIX_ENCLAVE_MAX_FEATURES);
  g_assert_cmpuint (feats[0].x & 0xffff, ==, feats[0].x & 0xfff0);

  /* Features must not be truncated solely to the top-left corner. */
  gboolean has_right_or_bottom = FALSE;
  for (guint i = 0; i < n; i++) {
    if ((feats[i].x >> 8) > w / 2 || (feats[i].y >> 8) > h / 2) {
      has_right_or_bottom = TRUE;
      break;
    }
  }
  g_assert_true (has_right_or_bottom);

  /* Coordinates >= 256 px must not wrap modulo 256 (regression for & 0xfff0u). */
  const guint tw = 264, th = 512;
  g_autofree guint16 *tall = g_new0 (guint16, (gsize)tw * th);
  for (guint y = 300; y < 440; y++) {
    for (guint x = 180; x < 260; x++) {
      gdouble v = 0.5 + 0.5 * sin (x * 0.55 + y * 0.25);
      tall[(gsize)y * tw + x] = (guint16)(v * 4095.0 + 0.5);
    }
  }
  guint tn = 0;
  g_assert_true (goodix_enclave_extract_features (tall, tw, th, feats, &tn, &e));
  g_assert_no_error (e);
  g_assert_cmpuint (tn, >=, 4);
  gboolean has_y_ge_256 = FALSE;
  for (guint i = 0; i < tn; i++) {
    g_assert_cmpuint (feats[i].y >> 8, <, th);
    if ((feats[i].y >> 8) >= 256)
      has_y_ge_256 = TRUE;
  }
  g_assert_true (has_y_ge_256);
}

static void
test_roundtrip_and_match (void)
{
  const guint w = 128, h = 96;
  g_autofree guint16 *frames = g_new (guint16, (gsize)12 * w * h);
  for (guint f = 0; f < 12; f++)
    make_ridge_pattern (frames + (gsize)f * w * h, w, h,
                        (gint)(f % 3) - 1, (gint)(f / 4) - 1,
                        64.0, 48.0, 0.65, 100 + f);

  GoodixEnclaveTemplate *tpl = NULL;
  GError *e = NULL;
  g_assert_true (goodix_enclave_enroll (frames, 12, w, h, &tpl, &e));
  g_assert_no_error (e);
  g_assert_cmpuint (goodix_enclave_template_count (tpl), ==, 12);

  g_autoptr(GBytes) packed = goodix_enclave_template_pack (tpl, &e);
  g_assert_nonnull (packed);
  g_assert_no_error (e);

  GoodixEnclaveTemplate *unpacked = goodix_enclave_template_unpack (packed, &e);
  g_assert_nonnull (unpacked);
  g_assert_no_error (e);
  g_assert_cmpuint (goodix_enclave_template_count (unpacked), ==, 12);

  /* Every single subtemplate must survive pack/unpack intact. */
  for (guint i = 0; i < 12; i++) {
    g_assert_cmpuint (goodix_enclave_template_sub_count (unpacked, i), ==,
                      goodix_enclave_template_sub_count (tpl, i));
    g_assert_cmpuint (goodix_enclave_template_sub_count (unpacked, i), >=, 10);
  }

  /* Corrupted CRC must fail unpack cleanly. */
  gsize plen = g_bytes_get_size (packed);
  g_autofree guint8 *bad = g_malloc (plen);
  memcpy (bad, g_bytes_get_data (packed, NULL), plen);
  bad[plen / 2] ^= 0xff;
  g_autoptr(GBytes) bad_bytes = g_bytes_new (bad, plen);
  g_assert_null (goodix_enclave_template_unpack (bad_bytes, &e));
  g_assert_nonnull (e);
  g_clear_error (&e);

  /* Identical frame must strongly accept. */
  gdouble same = goodix_enclave_verify (unpacked, frames, w, h);
  g_assert_cmpfloat (same, >=, 0.90);

  /* Shifted + noisy genuine frame must accept. */
  g_autofree guint16 *genuine_shifted = g_new (guint16, (gsize)w * h);
  make_ridge_pattern (genuine_shifted, w, h, 5, -4, 64.0, 48.0, 0.65, 999);
  gdouble genuine = goodix_enclave_verify (unpacked, genuine_shifted, w, h);
  g_assert_cmpfloat (genuine, >=, GOODIX_ENCLAVE_ACCEPT_THRESHOLD);

  /* Different ridge pattern (impostor) must reject. */
  g_autofree guint16 *impostor_frame = g_new (guint16, (gsize)w * h);
  make_ridge_pattern (impostor_frame, w, h, 0, 0, 22.0, 77.0, 0.95, 777);
  gdouble impostor = goodix_enclave_verify (unpacked, impostor_frame, w, h);
  g_assert_cmpfloat (impostor, <, GOODIX_ENCLAVE_ACCEPT_THRESHOLD);

  /* Pure random noise must reject. */
  g_autofree guint16 *noise = g_new (guint16, (gsize)w * h);
  make_random_frame (noise, w, h, 12345);
  gdouble noise_score = goodix_enclave_verify (unpacked, noise, w, h);
  g_assert_cmpfloat (noise_score, <, GOODIX_ENCLAVE_ACCEPT_THRESHOLD);

  g_test_message ("scores: same=%.3f genuine_shifted=%.3f impostor=%.3f noise=%.3f",
                  same, genuine, impostor, noise_score);

  goodix_enclave_template_free (tpl);
  goodix_enclave_template_free (unpacked);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/enclave/blur-box", test_blur_box);
  g_test_add_func ("/enclave/blur-gauss", test_blur_gauss);
  g_test_add_func ("/enclave/atan2", test_atan2);
  g_test_add_func ("/enclave/quality", test_quality);
  g_test_add_func ("/enclave/features", test_features);
  g_test_add_func ("/enclave/roundtrip-match", test_roundtrip_and_match);
  return g_test_run ();
}
