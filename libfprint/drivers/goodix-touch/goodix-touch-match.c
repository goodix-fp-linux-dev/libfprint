/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "goodix-touch-internal.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static gdouble
patch_sim_pi_inv (const gint8 a[GT_PATCH_LEN], const gint8 b[GT_PATCH_LEN])
{
  gint64 d0 = 0, d1 = 0, na = 0, nb = 0;
  for (guint i = 0; i < GT_PATCH_LEN; i++) {
    gint va = a[i];
    gint vb0 = b[i];
    gint vb1 = b[GT_PATCH_LEN - 1 - i];
    d0 += (gint64)va * vb0;
    d1 += (gint64)va * vb1;
    na += (gint64)va * va;
    nb += (gint64)vb0 * vb0;
  }
  if (na <= 0 || nb <= 0)
    return 0.0;
  gint64 best = d0 > d1 ? d0 : d1;
  return (gdouble)best / sqrt ((gdouble)na * (gdouble)nb);
}

static inline guint8
rev_byte (guint8 b)
{
  b = (guint8)(((b & 0xf0u) >> 4) | ((b & 0x0fu) << 4));
  b = (guint8)(((b & 0xccu) >> 2) | ((b & 0x33u) << 2));
  b = (guint8)(((b & 0xaau) >> 1) | ((b & 0x55u) << 1));
  return b;
}

/* Pi-invariant 128-bit binary descriptor similarity in [0, 1] via XOR+popcount. */
static gdouble
binary_sim_pi_inv (const guint8 a[GT_MAX_BINARY_BYTES],
                   const guint8 b[GT_MAX_BINARY_BYTES])
{
  guint d0 = 0, d1 = 0;
  for (guint i = 0; i < GT_MAX_BINARY_BYTES; i++) {
    d0 += (guint)__builtin_popcount ((unsigned)(a[i] ^ b[i]));
    guint8 rb = rev_byte (b[GT_MAX_BINARY_BYTES - 1u - i]);
    d1 += (guint)__builtin_popcount ((unsigned)(a[i] ^ rb));
  }
  guint best = d0 < d1 ? d0 : d1;
  return 1.0 - (gdouble)best / 128.0;
}

static gdouble
feature_similarity (const GoodixTouchOptions *opts,
                    const GoodixTouchFeature *a,
                    const GoodixTouchFeature *b)
{
  if (opts->desc_mode == GOODIX_TOUCH_DESC_BINARY_PAIR) {
    if (!a->has_binary || !b->has_binary)
      return 0.0;
    return binary_sim_pi_inv (a->binary, b->binary);
  }
  if (opts->desc_mode == GOODIX_TOUCH_DESC_HYBRID) {
    gboolean hf = a->has_fine && b->has_fine;
    gboolean hb = a->has_binary && b->has_binary;
    if (hf && hb)
      return 0.55 * patch_sim_pi_inv (a->fine, b->fine) +
             0.45 * binary_sim_pi_inv (a->binary, b->binary);
    if (hf) return patch_sim_pi_inv (a->fine, b->fine);
    if (hb) return binary_sim_pi_inv (a->binary, b->binary);
    return 0.0;
  }
  /* PATCH_4X4 (enclave default) */
  gboolean hf = a->has_fine && b->has_fine;
  gboolean hc = a->has_coarse && b->has_coarse;
  if (hf && hc)
    return 0.5 * patch_sim_pi_inv (a->fine, b->fine) +
           0.5 * patch_sim_pi_inv (a->coarse, b->coarse);
  if (hf) return patch_sim_pi_inv (a->fine, b->fine);
  if (hc) return patch_sim_pi_inv (a->coarse, b->coarse);
  return 0.0;
}

static gint16
wrap_angle_q12 (gint32 d, gint32 range)
{
  gint32 period = range * 2;
  if (d > range) d -= period;
  else if (d < -range) d += period;
  return (gint16)d;
}

static gint
modal_offset_q12 (const gint16 *residuals, guint count, gint32 range)
{
  gint hist[9] = { 0 };
  for (guint i = 0; i < count; i++) {
    gint bin = ((gint)(residuals[i] + range) * 9) / (range * 2);
    bin = CLAMP (bin, 0, 8);
    hist[bin]++;
  }
  gint best_bin = 0;
  for (gint b = 1; b < 9; b++)
    if (hist[b] > hist[best_bin])
      best_bin = b;
  return ((best_bin - 4) * range * 2 + 4) / 9;
}

static void
outlier_filter (const gint16 *residuals, gint *keep, guint count,
                gint tight_gate, gint reject_gate)
{
  for (guint i = 0; i < count; i++)
    keep[i] = 1;
  for (gint iter = 0; iter < 31; iter++) {
    gint sum = 0, n = 0;
    for (guint i = 0; i < count; i++)
      if (keep[i]) { sum += residuals[i]; n++; }
    if (n == 0) return;
    gint mean = ((n >> 1) + sum) / n;
    gint worst = -1, worst_delta = -1;
    for (guint i = 0; i < count; i++) {
      if (!keep[i]) continue;
      gint d = ABS ((gint)residuals[i] - mean);
      if (d > worst_delta) { worst_delta = d; worst = (gint)i; }
    }
    if (worst < 0) return;
    keep[worst] = 0;
    sum = 0; n = 0;
    for (guint i = 0; i < count; i++)
      if (keep[i]) { sum += residuals[i]; n++; }
    if (n == 0) { keep[worst] = 1; return; }
    mean = ((n >> 1) + sum) / n;
    gint d = ABS ((gint)residuals[worst] - mean);
    if (d <= tight_gate || d >= reject_gate) {
      keep[worst] = 1;
      return;
    }
  }
}

typedef struct {
  guint   ia;
  guint   ib;
  gdouble sim;
} MatchPair;

static int
cmp_pair_desc (const void *a, const void *b)
{
  const MatchPair *pa = a;
  const MatchPair *pb = b;
  if (pb->sim > pa->sim) return 1;
  if (pb->sim < pa->sim) return -1;
  return 0;
}

static guint
build_correspondences (const GoodixTouchOptions *opts,
                       const GoodixTouchProbe   *a,
                       const GoodixTouchProbe   *b,
                       guint                     pair_cap,
                       MatchPair                *out_pairs)
{
  guint ca = MIN (a->count, GOODIX_TOUCH_MAX_FEATURES);
  guint cb = MIN (b->count, GOODIX_TOUCH_MAX_FEATURES);
  gdouble min_sim = (opts->desc_mode == GOODIX_TOUCH_DESC_BINARY_PAIR)
                    ? MAX (0.55, opts->min_desc_sim)
                    : opts->min_desc_sim;

  gint best_b[GOODIX_TOUCH_MAX_FEATURES];
  gdouble bsim_a[GOODIX_TOUCH_MAX_FEATURES], ssim_a[GOODIX_TOUCH_MAX_FEATURES];
  gint best_a[GOODIX_TOUCH_MAX_FEATURES];
  gdouble bsim_b[GOODIX_TOUCH_MAX_FEATURES];

  for (guint i = 0; i < ca; i++) {
    best_b[i] = -1;
    bsim_a[i] = min_sim;
    ssim_a[i] = 0.0;
  }
  for (guint j = 0; j < cb; j++) {
    best_a[j] = -1;
    bsim_b[j] = min_sim;
  }

  for (guint i = 0; i < ca; i++) {
    for (guint j = 0; j < cb; j++) {
      gdouble s = feature_similarity (opts, &a->feats[i], &b->feats[j]);
      if (s > bsim_a[i]) {
        ssim_a[i] = bsim_a[i];
        bsim_a[i] = s;
        best_b[i] = (gint)j;
      } else if (s > ssim_a[i]) {
        ssim_a[i] = s;
      }
      if (s > bsim_b[j]) {
        bsim_b[j] = s;
        best_a[j] = (gint)i;
      }
    }
  }

  MatchPair raw[GOODIX_TOUCH_MAX_FEATURES];
  guint n_raw = 0;
  for (guint i = 0; i < ca; i++) {
    gint j = best_b[i];
    if (j < 0) continue;

    /* Lowe-style ratio check on similarity (distance = 1 - sim) */
    gdouble d1 = MAX (0.0, 1.0 - bsim_a[i]);
    gdouble d2 = MAX (1e-6, 1.0 - ssim_a[i]);
    gboolean ratio_ok = (d1 < opts->ratio_threshold * d2);
    gboolean mutual_ok = (best_a[j] == (gint)i);

    gboolean keep = FALSE;
    if (opts->corr_mode == GOODIX_TOUCH_CORR_MUTUAL_BEST)
      keep = mutual_ok;
    else if (opts->corr_mode == GOODIX_TOUCH_CORR_RATIO_DEDUP)
      keep = ratio_ok;
    else /* MUTUAL_RATIO */
      keep = mutual_ok && ratio_ok;

    if (keep)
      raw[n_raw++] = (MatchPair){ i, (guint)j, bsim_a[i] };
  }

  qsort (raw, n_raw, sizeof (MatchPair), cmp_pair_desc);

  /* Optional spatial target dedup (Chicago select_candidates idea). */
  guint n_out = 0;
  for (guint k = 0; k < n_raw && n_out < pair_cap; k++) {
    if (opts->corr_mode == GOODIX_TOUCH_CORR_RATIO_DEDUP) {
      gboolean dup = FALSE;
      gdouble bx = b->feats[raw[k].ib].x / 256.0;
      gdouble by = b->feats[raw[k].ib].y / 256.0;
      for (guint m = 0; m < n_out; m++) {
        gdouble ox = b->feats[out_pairs[m].ib].x / 256.0;
        gdouble oy = b->feats[out_pairs[m].ib].y / 256.0;
        gdouble dx = bx - ox, dy = by - oy;
        if (dx * dx + dy * dy < 16.0) {
          dup = TRUE;
          break;
        }
      }
      if (dup) continue;
    }
    out_pairs[n_out++] = raw[k];
  }
  return n_out;
}

/* Solve 3x3 linear system A*x = b via Gaussian elimination with partial pivot. */
static gboolean
solve_3x3 (gdouble A[3][3], gdouble b[3], gdouble x[3])
{
  gdouble M[3][4];
  for (gint r = 0; r < 3; r++) {
    for (gint c = 0; c < 3; c++) M[r][c] = A[r][c];
    M[r][3] = b[r];
  }
  for (gint col = 0; col < 3; col++) {
    gint piv = col;
    for (gint r = col + 1; r < 3; r++)
      if (fabs (M[r][col]) > fabs (M[piv][col]))
        piv = r;
    if (fabs (M[piv][col]) < 1e-8)
      return FALSE;
    if (piv != col)
      for (gint c = col; c < 4; c++) {
        gdouble tmp = M[col][c];
        M[col][c] = M[piv][c];
        M[piv][c] = tmp;
      }
    for (gint r = col + 1; r < 3; r++) {
      gdouble f = M[r][col] / M[col][col];
      for (gint c = col; c < 4; c++)
        M[r][c] -= f * M[col][c];
    }
  }
  for (gint r = 2; r >= 0; r--) {
    gdouble s = M[r][3];
    for (gint c = r + 1; c < 3; c++)
      s -= M[r][c] * x[c];
    x[r] = s / M[r][r];
    if (!isfinite (x[r]))
      return FALSE;
  }
  return TRUE;
}

/* Bounded affine check: reject extreme scale/shear/reflection/NaN (Chicago scale gate). */
static gboolean
affine_is_sane (const gdouble t[6])
{
  for (guint i = 0; i < 6; i++)
    if (!isfinite (t[i]))
      return FALSE;
  gdouble det = t[0] * t[4] - t[1] * t[3];
  if (!(det >= 0.78 && det <= 1.30))
    return FALSE;
  gdouble sx = sqrt (t[0] * t[0] + t[3] * t[3]);
  gdouble sy = sqrt (t[1] * t[1] + t[4] * t[4]);
  if (!(sx >= 0.88 && sx <= 1.14 && sy >= 0.88 && sy <= 1.14))
    return FALSE;
  gdouble cos_ang = (t[0] * t[1] + t[3] * t[4]) / (sx * sy);
  if (!(fabs (cos_ang) <= 0.14))
    return FALSE;
  return TRUE;
}

/* Fit least-squares affine mapping B -> A from inlier pairs. */
static gboolean
fit_bounded_affine (const GoodixTouchProbe *a,
                    const GoodixTouchProbe *b,
                    const MatchPair        *pairs,
                    const guint8           *inlier_mask,
                    guint                   n_pairs,
                    gdouble                 out_t[6])
{
  gdouble G[3][3] = { { 0 } };
  gdouble rx[3] = { 0 }, ry[3] = { 0 };
  guint cnt = 0;

  for (guint k = 0; k < n_pairs; k++) {
    if (!inlier_mask[k]) continue;
    gdouble bx = b->feats[pairs[k].ib].x / 256.0;
    gdouble by = b->feats[pairs[k].ib].y / 256.0;
    gdouble ax = a->feats[pairs[k].ia].x / 256.0;
    gdouble ay = a->feats[pairs[k].ia].y / 256.0;
    gdouble v[3] = { bx, by, 1.0 };
    for (gint r = 0; r < 3; r++) {
      for (gint c = 0; c < 3; c++) G[r][c] += v[r] * v[c];
      rx[r] += v[r] * ax;
      ry[r] += v[r] * ay;
    }
    cnt++;
  }
  if (cnt < 4)
    return FALSE;

  gdouble G2[3][3];
  memcpy (G2, G, sizeof (G));
  gdouble sx[3], sy[3];
  if (!solve_3x3 (G, rx, sx) || !solve_3x3 (G2, ry, sy))
    return FALSE;

  gdouble cand[6] = { sx[0], sx[1], sx[2], sy[0], sy[1], sy[2] };
  if (!affine_is_sane (cand))
    return FALSE;
  memcpy (out_t, cand, sizeof (cand));
  return TRUE;
}

/* Dense packed bit-plane verifier (ridge polarity + secondary quantile + bidirectional overlap).
 * transform t maps probe (B) -> gallery (A). */
static void
verify_dense_map (const GoodixTouchMetricMap *A,
                  const GoodixTouchMetricMap *B,
                  const gdouble               t[6],
                  gboolean                    shift_1px,
                  gdouble                    *ridge_out,
                  gdouble                    *sec_out,
                  gdouble                    *overlap_out)
{
  gdouble det = t[0] * t[4] - t[1] * t[3];
  if (fabs (det) < 1e-6) {
    *ridge_out = 0.0;
    *sec_out = 0.0;
    *overlap_out = 0.0;
    return;
  }
  /* Inverse transform mapping gallery (A) -> probe (B) in full-res coords */
  gdouble it0 =  t[4] / det;
  gdouble it1 = -t[1] / det;
  gdouble it2 = (t[1] * t[5] - t[4] * t[2]) / det;
  gdouble it3 = -t[3] / det;
  gdouble it4 =  t[0] / det;
  gdouble it5 = (t[3] * t[2] - t[0] * t[5]) / det;

  static const gint8 shifts[5][2] = { {0,0}, {-1,0}, {1,0}, {0,-1}, {0,1} };
  gint n_shifts = shift_1px ? 5 : 1;

  guint stepA = A->step;
  guint stepB = B->step;
  gdouble best_ridge = 0.0;
  gdouble best_sec = 0.0;
  gdouble best_overlap = 0.0;

  for (gint si = 0; si < n_shifts; si++) {
    gdouble sdx = (gdouble)shifts[si][0];
    gdouble sdy = (gdouble)shifts[si][1];
    guint ov = 0, r_eq = 0;
    guint sa1 = 0, sb1 = 0, s_both = 0;

    for (guint my = 0; my < A->mh; my++) {
      gdouble ay = (gdouble)(my * stepA);
      for (guint mx = 0; mx < A->mw; mx++) {
        guint abit = my * A->mw + mx;
        if (!gt_get_bit (A->valid_bits, abit))
          continue;
        gdouble ax = (gdouble)(mx * stepA);
        gdouble fbx = (it0 * ax + it1 * ay + it2 + sdx) / (gdouble)stepB;
        gdouble fby = (it3 * ax + it4 * ay + it5 + sdy) / (gdouble)stepB;
        if (!isfinite (fbx) || !isfinite (fby) ||
            fbx < -0.5 || fby < -0.5 ||
            fbx >= (gdouble)B->mw - 0.5 || fby >= (gdouble)B->mh - 0.5)
          continue;
        gint bmx = (gint)lrint (fbx);
        gint bmy = (gint)lrint (fby);
        if (bmx < 0 || bmx >= (gint)B->mw || bmy < 0 || bmy >= (gint)B->mh)
          continue;
        guint bbit = (guint)bmy * B->mw + (guint)bmx;
        if (!gt_get_bit (B->valid_bits, bbit))
          continue;
        ov++;
        if (gt_get_bit (A->ridge_bits, abit) == gt_get_bit (B->ridge_bits, bbit))
          r_eq++;
        guint a_s = gt_get_bit (A->secondary_bits, abit);
        guint b_s = gt_get_bit (B->secondary_bits, bbit);
        sa1 += a_s;
        sb1 += b_s;
        s_both += (a_s & b_s);
      }
    }

    if (ov < 48)
      continue;

    gdouble ov_a = A->valid_count ? (gdouble)ov / (gdouble)A->valid_count : 0.0;
    gdouble ov_b = B->valid_count ? (gdouble)ov / (gdouble)B->valid_count : 0.0;
    gdouble overlap = MAX (ov_a, ov_b);
    /* Centered ridge polarity correlation: random=0.0, identical=1.0 */
    gdouble r_agree = (gdouble)r_eq / (gdouble)ov;
    gdouble r_score = CLAMP ((r_agree - 0.5) * 2.0, 0.0, 1.0);
    /* Balanced Dice/F1 excess over chance for sparse 80th-pct secondary plane
     * (avoids inflated accuracy from matching background zeros). */
    gdouble s_denom = (gdouble)(sa1 + sb1);
    gdouble s_dice = s_denom > 0.0 ? (2.0 * (gdouble)s_both / s_denom) : 0.0;
    gdouble s_chance = (sa1 > 0 && sb1 > 0)
                       ? (2.0 * (gdouble)sa1 * (gdouble)sb1 / ((gdouble)ov * s_denom))
                       : 0.0;
    gdouble s_score = (1.0 - s_chance > 1e-3)
                      ? CLAMP ((s_dice - s_chance) / (1.0 - s_chance), 0.0, 1.0)
                      : 0.0;

    if (r_score > best_ridge) {
      best_ridge = r_score;
      best_sec = s_score;
      best_overlap = overlap;
    }
  }

  *ridge_out = best_ridge;
  *sec_out = best_sec;
  *overlap_out = best_overlap;
}

typedef struct {
  guint   inliers;
  gdouble mean_sim;
  gdouble err_sum;
  gdouble transform[6];
  guint8  mask[GOODIX_TOUCH_MAX_FEATURES];
} GeomHyp;

static int
cmp_hyp_desc (const void *a, const void *b)
{
  const GeomHyp *ha = a;
  const GeomHyp *hb = b;
  if (hb->inliers != ha->inliers)
    return (int)hb->inliers - (int)ha->inliers;
  gdouble sa = ha->mean_sim;
  gdouble sb = hb->mean_sim;
  if (sb > sa) return 1;
  if (sb < sa) return -1;
  return 0;
}

gboolean
goodix_touch_match_probes (const GoodixTouchProfile *profile,
                           const GoodixTouchOptions *opts,
                           const GoodixTouchProbe   *a,
                           const GoodixTouchProbe   *b,
                           GoodixTouchMatchDetail   *detail)
{
  GoodixTouchMatchDetail res;
  memset (&res, 0, sizeof (res));
  res.best_sub = -1;

  if (!profile || !a || !b || a->count < 3 || b->count < 3) {
    if (detail) *detail = res;
    return FALSE;
  }

  GoodixTouchOptions def = goodix_touch_default_options ();
  if (!opts) opts = &def;

  if (opts->verify_mode == GOODIX_TOUCH_VERIFY_DUAL_BITS &&
      (!a->map.ridge_bits || !a->map.secondary_bits || !a->map.valid_bits ||
       !b->map.ridge_bits || !b->map.secondary_bits || !b->map.valid_bits ||
       a->map.step == 0 || b->map.step == 0 ||
       a->map.nbytes == 0 || b->map.nbytes == 0)) {
    if (detail) *detail = res;
    return FALSE;
  }

  guint pair_cap = CLAMP (profile->pair_cap, 16u, GOODIX_TOUCH_MAX_FEATURES);
  MatchPair pairs[GOODIX_TOUCH_MAX_FEATURES];
  guint n_pairs = build_correspondences (opts, a, b, pair_cap, pairs);

  guint min_in = opts->min_verify_inliers;
  if (opts->verify_mode == GOODIX_TOUCH_VERIFY_GEOM_ONLY && min_in < 4)
    min_in = 4;
  if (n_pairs < min_in) {
    if (detail) *detail = res;
    return FALSE;
  }

  /* Orientation residual recentering (9-bin modal bin) + iterative outlier filter. */
  gint16 raw_res[GOODIX_TOUCH_MAX_FEATURES];
  gint16 rec_res[GOODIX_TOUCH_MAX_FEATURES];
  gint keep[GOODIX_TOUCH_MAX_FEATURES];
  for (guint k = 0; k < n_pairs; k++) {
    raw_res[k] = wrap_angle_q12 ((gint32)a->feats[pairs[k].ia].orientation -
                                 (gint32)b->feats[pairs[k].ib].orientation,
                                 GOODIX_TOUCH_HALF_PI_Q12);
  }
  gint modal_off = modal_offset_q12 (raw_res, n_pairs, GOODIX_TOUCH_HALF_PI_Q12);
  for (guint k = 0; k < n_pairs; k++)
    rec_res[k] = wrap_angle_q12 ((gint32)raw_res[k] - modal_off,
                                 GOODIX_TOUCH_HALF_PI_Q12);
  outlier_filter (rec_res, keep, n_pairs, 0x200, 0x3044);

  MatchPair ori_pairs[GOODIX_TOUCH_MAX_FEATURES];
  guint n_ori = 0;
  gdouble dtheta_sum = 0.0;
  for (guint k = 0; k < n_pairs; k++) {
    if (keep[k] && ABS ((gint)rec_res[k]) <= 0x450) {
      ori_pairs[n_ori++] = pairs[k];
      dtheta_sum += (gdouble)rec_res[k];
    }
  }
  if (n_ori < min_in) {
    if (detail) *detail = res;
    return FALSE;
  }

  gdouble theta = ((gdouble)modal_off + dtheta_sum / (gdouble)n_ori) *
                  (G_PI / (gdouble)GOODIX_TOUCH_PI_Q12);

  /* Collect top rigid hypotheses across theta and theta+pi. */
  GeomHyp hyps[12];
  guint n_hyps = 0;

  for (gint flip = 0; flip < 2; flip++) {
    gdouble ang = theta + (flip ? G_PI : 0.0);
    gdouble cs = cos (ang), sn = sin (ang);

    for (guint seed = 0; seed < n_ori; seed++) {
      gdouble ax0 = a->feats[ori_pairs[seed].ia].x / 256.0;
      gdouble ay0 = a->feats[ori_pairs[seed].ia].y / 256.0;
      gdouble bx0 = b->feats[ori_pairs[seed].ib].x / 256.0;
      gdouble by0 = b->feats[ori_pairs[seed].ib].y / 256.0;

      GeomHyp h;
      memset (&h, 0, sizeof (h));
      gdouble sim_sum = 0.0;
      for (guint k = 0; k < n_ori; k++) {
        gdouble dax = a->feats[ori_pairs[k].ia].x / 256.0 - ax0;
        gdouble day = a->feats[ori_pairs[k].ia].y / 256.0 - ay0;
        gdouble dbx = b->feats[ori_pairs[k].ib].x / 256.0 - bx0;
        gdouble dby = b->feats[ori_pairs[k].ib].y / 256.0 - by0;
        gdouble rbx = cs * dbx - sn * dby;
        gdouble rby = sn * dbx + cs * dby;
        gdouble ex = dax - rbx, ey = day - rby;
        gdouble err = sqrt (ex * ex + ey * ey);
        gdouble mag = sqrt (dax * dax + day * day);
        gdouble tol = MAX (4.0, 0.15 * mag);
        if (err <= tol) {
          h.mask[k] = 1;
          h.inliers++;
          sim_sum += ori_pairs[k].sim;
          h.err_sum += err;
        }
      }
      if (h.inliers < min_in)
        continue;

      h.mean_sim = sim_sum / (gdouble)h.inliers;
      h.transform[0] = cs;
      h.transform[1] = -sn;
      h.transform[2] = ax0 - (cs * bx0 - sn * by0);
      h.transform[3] = sn;
      h.transform[4] = cs;
      h.transform[5] = ay0 - (sn * bx0 + cs * by0);

      /* Keep top-K distinct hypotheses (skip near-identical translations). */
      gboolean dup = FALSE;
      for (guint m = 0; m < n_hyps; m++) {
        gdouble dtx = h.transform[2] - hyps[m].transform[2];
        gdouble dty = h.transform[5] - hyps[m].transform[5];
        if (dtx * dtx + dty * dty < 9.0 &&
            fabs (h.transform[0] - hyps[m].transform[0]) < 0.15) {
          if (h.inliers > hyps[m].inliers ||
              (h.inliers == hyps[m].inliers && h.mean_sim > hyps[m].mean_sim))
            hyps[m] = h;
          dup = TRUE;
          break;
        }
      }
      if (!dup) {
        if (n_hyps < G_N_ELEMENTS (hyps)) {
          hyps[n_hyps++] = h;
        } else {
          qsort (hyps, n_hyps, sizeof (GeomHyp), cmp_hyp_desc);
          if (cmp_hyp_desc (&h, &hyps[n_hyps - 1]) < 0)
            hyps[n_hyps - 1] = h;
        }
      }
    }
  }

  if (n_hyps == 0) {
    if (detail) *detail = res;
    return FALSE;
  }

  qsort (hyps, n_hyps, sizeof (GeomHyp), cmp_hyp_desc);
  guint denom = MIN (32u, MIN (a->count, b->count));
  guint eval_n = (opts->verify_mode == GOODIX_TOUCH_VERIFY_DUAL_BITS)
                 ? MIN (n_hyps, 6u) : 1u;

  for (guint hi = 0; hi < eval_n; hi++) {
    GeomHyp *h = &hyps[hi];
    gdouble t[6];
    memcpy (t, h->transform, sizeof (t));

    if (opts->align_mode == GOODIX_TOUCH_ALIGN_AFFINE && h->inliers >= 4) {
      gdouble aff[6];
      if (fit_bounded_affine (a, b, ori_pairs, h->mask, n_ori, aff)) {
        /* Keep affine if it maintains or improves inliers */
        guint aff_in = 0;
        for (guint k = 0; k < n_ori; k++) {
          gdouble bx = b->feats[ori_pairs[k].ib].x / 256.0;
          gdouble by = b->feats[ori_pairs[k].ib].y / 256.0;
          gdouble ax = a->feats[ori_pairs[k].ia].x / 256.0;
          gdouble ay = a->feats[ori_pairs[k].ia].y / 256.0;
          gdouble px = aff[0] * bx + aff[1] * by + aff[2];
          gdouble py = aff[3] * bx + aff[4] * by + aff[5];
          if (hypot (ax - px, ay - py) <= 4.5)
            aff_in++;
        }
        if (aff_in >= h->inliers) {
          memcpy (t, aff, sizeof (t));
          h->inliers = aff_in;
        }
      }
    }

    gdouble inlier_ratio = denom ? (gdouble)h->inliers / (gdouble)denom : 0.0;
    gdouble count_factor = MIN (1.0, (gdouble)h->inliers / 10.0);
    gdouble geom = CLAMP ((0.55 * inlier_ratio + 0.45 * h->mean_sim) * count_factor, 0.0, 1.0);

    gdouble ridge = 0.0, sec = 0.0, overlap = 0.0;
    gdouble score = geom;

    if (opts->verify_mode == GOODIX_TOUCH_VERIFY_DUAL_BITS) {
      verify_dense_map (&a->map, &b->map, t, opts->refine_shift_1px,
                        &ridge, &sec, &overlap);
      /* Late rejection: require minimum bidirectional overlap */
      if (overlap < profile->min_overlap_ratio)
        continue;
      /* Fuse keypoint geometry + dense ridge polarity + balanced secondary.
       * Late rejection enforces dense corroboration so lucky 3-4 point
       * geometric coincidences on impostors collapse to 0.000. */
      if (h->inliers < 4 && ridge < 0.45)
        continue;
      if (h->inliers < 6 && ridge < 0.25)
        continue;
      score = CLAMP (0.40 * geom + 0.45 * ridge + 0.15 * sec, 0.0, 1.0);
      if (h->inliers >= 4 && ridge >= 0.42) {
        gdouble boost = CLAMP (0.25 * MIN (1.0, h->inliers / 8.0) + 0.60 * ridge + 0.15 * sec, 0.0, 1.0);
        if (boost > score)
          score = boost;
      }
    }

    if (score > res.score) {
      res.score = score;
      res.geom_score = geom;
      res.ridge_score = ridge;
      res.secondary_score = sec;
      res.overlap_ratio = overlap;
      res.inliers = h->inliers;
      res.is_match = (score >= profile->accept_threshold);
      memcpy (res.transform, t, sizeof (t));
    }
  }

  if (detail) *detail = res;
  return res.is_match;
}
