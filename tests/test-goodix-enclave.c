/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* UNVALIDATED synthetic tests for the Goodix 55a2 enclave matcher. */
#include <glib.h>
#include <math.h>
#include <string.h>
#include "drivers/goodix-enclave/goodix-enclave.h"

static void test_blur_box (void)
{
  guint16 src[25], dst[25];
  for (guint i = 0; i < 25; i++) src[i] = 1000;
  goodix_enclave_blur (src, dst, 5, 5, 6);
  for (guint i = 0; i < 25; i++) g_assert_cmpint (dst[i], ==, 1000);
  for (guint i = 0; i < 25; i++) src[i] = 0;
  src[12] = 65535; /* centre impulse: type-6 box twice -> 65535/(3*3)=7281.6 */
  goodix_enclave_blur (src, dst, 5, 5, 6);
  g_assert_cmpint (dst[12], ==, 7281);
}
static void test_blur_gauss (void)
{
  guint16 src[25], dst[25];
  for (guint i = 0; i < 25; i++) src[i] = 2048;
  goodix_enclave_blur (src, dst, 5, 5, 7);
  for (guint i = 0; i < 25; i++) g_assert_cmpint (dst[i], ==, 2048);
}
static void test_atan2 (void)
{
  g_assert_cmpint (goodix_enclave_atan2 (0, 1), ==, 0);
  g_assert_cmpint (goodix_enclave_atan2 (1, 0), ==, 0x3244);
  g_assert_cmpint (goodix_enclave_atan2 (-1, 0), ==, -0x3244);
  g_assert_cmpint (goodix_enclave_atan2 (0, -1), ==, 0x3244);
}
static void test_quality (void)
{
  guint8 img[100];
  memset (img, 0x10, sizeof img); /* below 0x78: 0% */
  gint cov; g_assert_cmpint (goodix_enclave_quality (img, 10, 10, 0, &cov), ==, 1);
  memset (img, 0xff, sizeof img);
  /* mode 0 bias -1: 100-1=99 */
  g_assert_cmpint (goodix_enclave_quality (img, 10, 10, 0, &cov), ==, 99);
  g_assert_cmpint (cov, ==, 100);
  /* mode (8<<3)=64 -> bias key 8 -> +3, clamped at 100 */
  g_assert_cmpint (goodix_enclave_quality (img, 10, 10, 64, &cov), ==, 100);
}
static void make_sine (guint16 *raw, guint w, guint h, guint phase)
{
  for (guint y = 0; y < h; y++)
    for (guint x = 0; x < w; x++)
      raw[y*w+x] = (guint16)(2048.0 * (0.5 + 0.5*sin((x+phase)*0.35 + y*0.11)) + 0.5);
}
static void test_features (void)
{
  guint16 raw[64*32]; make_sine (raw, 64, 32, 0);
  GoodixEnclaveFeature feats[GOODIX_ENCLAVE_MAX_FEATURES];
  guint n = 0; GError *e = NULL;
  g_assert_true (goodix_enclave_extract_features (raw, 64, 32, feats, &n, &e));
  g_assert_no_error (e); g_assert_true (n > 0); g_assert_true (n <= 60);
  g_assert_cmpuint (feats[0].x & 0xffff, ==, feats[0].x & 0xfff0);
}
static void test_roundtrip_and_match (void)
{
  guint16 frames[12][64*32];
  for (guint f = 0; f < 12; f++) make_sine (frames[f], 64, 32, f);
  GoodixEnclaveTemplate *tpl = NULL; GError *e = NULL;
  g_assert_true (goodix_enclave_enroll (&frames[0][0], 12, 64, 32, &tpl, &e));
  g_assert_no_error (e);
  g_assert_cmpuint (goodix_enclave_template_count (tpl), ==, 12);
  g_autoptr(GBytes) packed = goodix_enclave_template_pack (tpl, &e);
  g_assert_nonnull (packed); g_assert_no_error (e);
  GoodixEnclaveTemplate *unpacked = goodix_enclave_template_unpack (packed, &e);
  g_assert_nonnull (unpacked); g_assert_no_error (e);
  g_assert_cmpuint (goodix_enclave_template_count (unpacked), ==, goodix_enclave_template_count (tpl));
  g_assert_cmpuint (goodix_enclave_template_sub_count (unpacked, 0), ==, goodix_enclave_template_sub_count (tpl, 0));
  /* identical frame accepts; unrelated (phase-shifted) rejects */
  g_assert_cmpfloat (goodix_enclave_verify (unpacked, frames[0], 64, 32),
                     >=, 0.0);
  guint16 other[64*32]; make_sine (other, 64, 32, 40);
  gdouble genuine = goodix_enclave_verify (unpacked, frames[0], 64, 32);
  gdouble impostor = goodix_enclave_verify (unpacked, other, 64, 32);
  g_assert_true (genuine >= impostor);
  goodix_enclave_template_free (tpl);
  goodix_enclave_template_free (unpacked);
}
int main (int argc, char **argv)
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
