/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Goodix 55a2-family enclave matcher — UNVALIDATED clean-room reimplementation
 * incorporating the decoded AdapterEnclave.signed.dll primitives:
 *   - FUN_180044970/FUN_180045970 separable blur kernels (type 6 / type 7)
 *   - FUN_1800463e0 3x3 Sobel gradients, cross (2*Gx*Gy) and anisotropy
 *   - FUN_18004cdb0 CORDIC atan2 (exact int16 Q12 LUT, 0x3244 = pi)
 *   - FUN_1800270c0 quality mode-bias table and [1,100] clamp
 *   - FUN_18002ea60 modal-bin orientation residual recentering
 *   - FUN_18002fd30 iterative farthest-from-mean outlier filter
 *   - TLV template pack/unpack (0x87 magic, 1-byte 0x93 terminator, CRC32)
 *
 * Local 4x4 fine/coarse descriptors and pairwise geometric consistency are
 * clean-room host matching components standing in for the undecoded SGX
 * dense orientation-plane scorer. Thresholds are UNVALIDATED on hardware
 * until tested against a real enroll/verify corpus.
 *
 * NO calidata loading: the vendor enclave calidata layout is documented but
 * not decoded for the host path. */
#include "goodix-enclave.h"
#include <gio/gio.h>
#include <math.h>
#include <string.h>

G_STATIC_ASSERT (sizeof (GoodixEnclaveFeature) == 56);

#define ENCLAVE_PI_Q12      0x3244  /* 12868 = pi * 4096 */
#define ENCLAVE_HALF_PI_Q12 0x1922  /* 6434  = (pi/2) * 4096 */
#define ENCLAVE_NMS_RADIUS  6       /* minimum pixel spacing between keypoints */
#define ENCLAVE_MAX_CAND    1024u   /* max local-max candidates before sort+NMS */
#define ENCLAVE_MIN_SIM     0.45    /* minimum descriptor cosine similarity */
#define ENCLAVE_MAX_SUBTPL  256u    /* sanity cap in template_unpack */

/* ---- kernels (KERNELS-AND-NMS.md) ---- */
static const gint32 k6[] = { 21845, 21845, 21845 };
static const gint32 k7[] = { 3571, 16004, 26386, 16004, 3571 };

static const gint32 *
kernel_for (guint type, guint *len, gint32 *sum)
{
  if (type == 6) { *len = 3; *sum = 65535; return k6; }
  *len = 5; *sum = 65536; return k7; /* default: type 7 */
}

void
goodix_enclave_blur (const guint16 *src, guint16 *dst, guint w, guint h, guint type)
{
  guint len = 0;
  gint32 sum = 1;
  const gint32 *k = kernel_for (type, &len, &sum);
  gint r = (gint)len / 2;
  g_autofree guint16 *tmp = g_new (guint16, (gsize)w * h);

  for (guint y = 0; y < h; y++)
    for (guint x = 0; x < w; x++) {
      gint64 acc = 0;
      for (gint i = -r; i <= r; i++) {
        gint xx = (gint)x + i;
        if (xx < 0) xx = 0;
        else if (xx >= (gint)w) xx = (gint)w - 1;
        acc += (gint64)k[i + r] * src[(gsize)y * w + xx];
      }
      tmp[(gsize)y * w + x] = (guint16)(acc / sum);
    }

  for (guint y = 0; y < h; y++)
    for (guint x = 0; x < w; x++) {
      gint64 acc = 0;
      for (gint i = -r; i <= r; i++) {
        gint yy = (gint)y + i;
        if (yy < 0) yy = 0;
        else if (yy >= (gint)h) yy = (gint)h - 1;
        acc += (gint64)k[i + r] * tmp[(gsize)yy * w + x];
      }
      dst[(gsize)y * w + x] = (guint16)(acc / sum);
    }
}

/* ---- Sobel (FUN_1800463e0): 3x3, weights 2x on centre column/row ---- */
void
goodix_enclave_sobel (const guint8 *src, guint w, guint h,
                      gint32 *gx, gint32 *gy, gint32 *cross, gint32 *aniso)
{
  gsize total = (gsize)w * h;

  if (w < 3 || h < 3) {
    memset (gx, 0, total * sizeof (gint32));
    memset (gy, 0, total * sizeof (gint32));
    memset (cross, 0, total * sizeof (gint32));
    memset (aniso, 0, total * sizeof (gint32));
    return;
  }

  for (guint y = 0; y < h; y++) {
    for (guint x = 0; x < w; x++) {
      gsize idx = (gsize)y * w + x;
      if (y == 0 || y + 1 == h || x == 0 || x + 1 == w) {
        gx[idx] = 0;
        gy[idx] = 0;
        cross[idx] = 0;
        aniso[idx] = 0;
        continue;
      }
      gint32 gxv = (gint32)src[(gsize)(y - 1) * w + x + 1] - (gint32)src[(gsize)(y - 1) * w + x - 1]
                 + 2 * ((gint32)src[idx + 1] - (gint32)src[idx - 1])
                 + (gint32)src[(gsize)(y + 1) * w + x + 1] - (gint32)src[(gsize)(y + 1) * w + x - 1];
      gint32 gyv = (gint32)src[(gsize)(y + 1) * w + x - 1] + 2 * (gint32)src[(gsize)(y + 1) * w + x]
                 + (gint32)src[(gsize)(y + 1) * w + x + 1]
                 - ((gint32)src[(gsize)(y - 1) * w + x - 1] + 2 * (gint32)src[(gsize)(y - 1) * w + x]
                 + (gint32)src[(gsize)(y - 1) * w + x + 1]);
      gx[idx] = gxv;
      gy[idx] = gyv;
      cross[idx] = 2 * gxv * gyv;
      aniso[idx] = gxv * gxv - gyv * gyv;
    }
  }
}

/* ---- CORDIC atan2 (FUN_18004cdb0) ----
 * DAT_1800792d0 reinterpreted as int16[13]: atan(2^-i) * 4096.
 * Returns Q12 angle in (-0x3244, 0x3244] where 0x3244 = pi, 0x1922 = pi/2. */
static const gint16 cordic_lut[13] = {
  3217, 1899, 1003, 509, 256, 128, 64, 32, 16, 8, 4, 2, 1
};

gint32
goodix_enclave_atan2 (gint32 y, gint32 x)
{
  gint64 ax = x < 0 ? -(gint64)x : (gint64)x;
  gint64 ay = y < 0 ? -(gint64)y : (gint64)y;

  if (ay == 0)
    return x > 0 ? 0 : ENCLAVE_PI_Q12; /* (0,0) and (-x,0) -> 0x3244 (GEA 0xBC960) */
  if (ax == 0)
    return y < 0 ? -ENCLAVE_HALF_PI_Q12 : ENCLAVE_HALF_PI_Q12;

  gint64 vx = ax;
  gint64 vy = ay;
  gint32 ang = 0;

  for (gint i = 0; i < 13; i++) {
    gint64 dx = vy >> i;
    gint64 dy = vx >> i;
    if (vy > 0) {
      vx += dx;
      vy -= dy;
      ang += cordic_lut[i];
    } else {
      vx -= dx;
      vy += dy;
      ang -= cordic_lut[i];
    }
    if (vy == 0)
      break;
  }

  if (x < 0)
    ang = ENCLAVE_PI_Q12 - ang;
  if (y < 0)
    ang = -ang;
  return ang;
}

/* ---- Quality core (simplified; mode-bias table + clamp match FUN_1800270c0) ----
 * NOTE: Full GEA 0x92430 parity (0xB4770 morph mask, 0x92250 raw score,
 * 0x927C0 variance scaling, gap attenuation) is still open. Flat low-contrast
 * images are rejected (matching GEA 0x92430 on all_121/all_180/all_255). */
gint
goodix_enclave_quality (const guint8 *img, guint w, guint h, guint mode, gint *cov)
{
  guint64 count = 0;
  guint64 total = (guint64)w * h;
  guint8 min_v = 255, max_v = 0;

  for (guint64 i = 0; i < total; i++) {
    guint8 v = img[i];
    if (v > 0x78)
      count++;
    if (v < min_v) min_v = v;
    if (v > max_v) max_v = v;
  }

  gboolean flat = (total == 0) || ((gint)max_v - (gint)min_v < 8);
  gint coverage_raw = (!flat && total) ? (gint)((count << 16) / total) : 0;
  if (cov)
    *cov = (coverage_raw * 100) >> 16;

  gint score = (!flat && total) ? (gint)((count * 100) / total) : 0;
  guint bias_key = (mode >> 3) & 0x3f;
  switch (bias_key) {
    case 0: case 2: case 9: case 10: score -= 1; break;
    case 6: score += 2; break;
    case 7: score -= 2; break;
    case 8: score += 3; break;
    case 0x3f: score -= 8; break;
    default: break;
  }
  if (score < 1) score = 1;
  if (score > 100) score = 100;
  return score;
}

/* ---- Feature extraction + local rotated descriptor ---- */
typedef struct {
  guint  x;
  guint  y;
  gint32 angle;   /* Q12 ridge orientation in [-0x1922, 0x1922] */
  guint  score;   /* gradient energy response */
} EnclaveCand;

static gint
cmp_cand (gconstpointer a, gconstpointer b, gpointer d)
{
  (void)d;
  const EnclaveCand *ca = a;
  const EnclaveCand *cb = b;
  if (cb->score != ca->score)
    return cb->score > ca->score ? 1 : -1;
  if (ca->y != cb->y)
    return ca->y < cb->y ? -1 : 1;
  return ca->x < cb->x ? -1 : (ca->x > cb->x ? 1 : 0);
}

static int
cmp_feature_qsort (const void *a, const void *b)
{
  guint16 qa = ((const GoodixEnclaveFeature *)a)->quality;
  guint16 qb = ((const GoodixEnclaveFeature *)b)->quality;
  return (int)qb - (int)qa;
}

static gdouble
sample_bilinear (const guint8 *gray, guint w, guint h, gdouble fx, gdouble fy)
{
  if (fx < 0.0) fx = 0.0;
  if (fy < 0.0) fy = 0.0;
  if (fx > (gdouble)(w - 1)) fx = (gdouble)(w - 1);
  if (fy > (gdouble)(h - 1)) fy = (gdouble)(h - 1);

  guint x0 = (guint)fx;
  guint y0 = (guint)fy;
  guint x1 = x0 + 1 < w ? x0 + 1 : x0;
  guint y1 = y0 + 1 < h ? y0 + 1 : y0;
  gdouble tx = fx - x0;
  gdouble ty = fy - y0;

  gdouble v00 = gray[(gsize)y0 * w + x0];
  gdouble v10 = gray[(gsize)y0 * w + x1];
  gdouble v01 = gray[(gsize)y1 * w + x0];
  gdouble v11 = gray[(gsize)y1 * w + x1];
  gdouble top = v00 + (v10 - v00) * tx;
  gdouble bot = v01 + (v11 - v01) * tx;
  return top + (bot - top) * ty;
}

/* Fill 16-byte quantized mean-centered normalized 4x4 rotated patch. */
static guint32
build_patch_4x4 (const guint8 *gray, guint w, guint h,
                 guint cx, guint cy, gdouble c, gdouble s,
                 gdouble step, gint8 out[16])
{
  gdouble vals[16];
  gdouble mean = 0.0;
  guint k = 0;

  for (gint gy = 0; gy < 4; gy++) {
    gdouble ly = (gy - 1.5) * step;
    for (gint gx = 0; gx < 4; gx++) {
      gdouble lx = (gx - 1.5) * step;
      gdouble px = (gdouble)cx + c * lx - s * ly;
      gdouble py = (gdouble)cy + s * lx + c * ly;
      vals[k] = sample_bilinear (gray, w, h, px, py);
      mean += vals[k];
      k++;
    }
  }
  mean /= 16.0;

  gdouble var = 0.0;
  for (guint i = 0; i < 16; i++) {
    gdouble d = vals[i] - mean;
    var += d * d;
  }
  gdouble std = sqrt (var / 16.0);
  if (std < 1e-3) {
    memset (out, 0, 16);
    return 0;
  }

  for (guint i = 0; i < 16; i++) {
    gdouble q = ((vals[i] - mean) / std) * 48.0;
    if (q > 127.0) q = 127.0;
    if (q < -127.0) q = -127.0;
    out[i] = (gint8)llround (q);
  }
  return (guint32)(std * 16.0);
}

static guint32
pack_u32_le (const gint8 b[4])
{
  return (guint32)(guint8)b[0] |
         ((guint32)(guint8)b[1] << 8) |
         ((guint32)(guint8)b[2] << 16) |
         ((guint32)(guint8)b[3] << 24);
}

static void
unpack_u32_le (guint32 v, gint8 b[4])
{
  b[0] = (gint8)(v & 0xffu);
  b[1] = (gint8)((v >> 8) & 0xffu);
  b[2] = (gint8)((v >> 16) & 0xffu);
  b[3] = (gint8)((v >> 24) & 0xffu);
}

static void
store_patch_fine (GoodixEnclaveFeature *rec, const gint8 p[16])
{
  rec->field_14 = pack_u32_le (p + 0);
  rec->field_18 = pack_u32_le (p + 4);
  rec->field_1c = pack_u32_le (p + 8);
  rec->field_20 = pack_u32_le (p + 12);
}

static void
store_patch_coarse (GoodixEnclaveFeature *rec, const gint8 p[16])
{
  rec->field_24 = pack_u32_le (p + 0);
  rec->field_28 = pack_u32_le (p + 4);
  rec->field_2c = pack_u32_le (p + 8);
  rec->field_30 = pack_u32_le (p + 12);
}

static void
load_patch_fine (const GoodixEnclaveFeature *rec, gint8 p[16])
{
  unpack_u32_le (rec->field_14, p + 0);
  unpack_u32_le (rec->field_18, p + 4);
  unpack_u32_le (rec->field_1c, p + 8);
  unpack_u32_le (rec->field_20, p + 12);
}

static void
load_patch_coarse (const GoodixEnclaveFeature *rec, gint8 p[16])
{
  unpack_u32_le (rec->field_24, p + 0);
  unpack_u32_le (rec->field_28, p + 4);
  unpack_u32_le (rec->field_2c, p + 8);
  unpack_u32_le (rec->field_30, p + 12);
}

/* Cosine similarity invariant to 180-degree (pi) ridge-orientation flip. */
static gdouble
patch_sim_pi_inv (const gint8 a[16], const gint8 b[16])
{
  gint64 dot0 = 0, dot180 = 0, na = 0, nb = 0;
  for (guint i = 0; i < 16; i++) {
    gint va = a[i];
    gint vb0 = b[i];
    gint vb1 = b[15 - i];
    dot0 += (gint64)va * vb0;
    dot180 += (gint64)va * vb1;
    na += (gint64)va * va;
    nb += (gint64)vb0 * vb0;
  }
  if (na == 0 || nb == 0)
    return 0.0;
  gdouble denom = sqrt ((gdouble)na * (gdouble)nb);
  gdouble s0 = (gdouble)dot0 / denom;
  gdouble s1 = (gdouble)dot180 / denom;
  return s0 > s1 ? s0 : s1;
}

gboolean
goodix_enclave_extract_features (const guint16 *raw, guint w, guint h,
                                 GoodixEnclaveFeature *out, guint *count_out,
                                 GError **error)
{
  if (!raw || w < 3 || h < 3 || !out || !count_out) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "bad feature extraction args");
    return FALSE;
  }

  gsize total = (gsize)w * h;
  g_autofree guint16 *blur = g_new (guint16, total);
  g_autofree guint8 *gray = g_new (guint8, total);
  g_autofree gint32 *gx = g_new (gint32, total);
  g_autofree gint32 *gy = g_new (gint32, total);
  g_autofree gint32 *cross = g_new (gint32, total);
  g_autofree gint32 *aniso = g_new (gint32, total);
  g_autofree gint64 *mag = g_new (gint64, total);

  /* Type-6 separable blur followed by 12->8 bit downshift into Sobel. */
  goodix_enclave_blur (raw, blur, w, h, 6);
  for (gsize i = 0; i < total; i++)
    gray[i] = (guint8)((blur[i] >> 4) & 0xff);

  goodix_enclave_sobel (gray, w, h, gx, gy, cross, aniso);

  gint64 max_mag = 0;
  for (gsize i = 0; i < total; i++) {
    gint64 m = (gint64)gx[i] * gx[i] + (gint64)gy[i] * gy[i];
    mag[i] = m;
    if (m > max_mag)
      max_mag = m;
  }

  if (max_mag == 0) {
    *count_out = 0;
    return TRUE;
  }

  /* Collect local maxima across the full image before sorting and NMS. */
  gint64 mag_floor = max_mag / 64;
  if (mag_floor < 16)
    mag_floor = 16;

  GArray *cands = g_array_new (FALSE, FALSE, sizeof (EnclaveCand));
  guint margin = (w >= 16 && h >= 16) ? 4 : 1;
  gboolean filter_zero_bg = (w >= 120 && h >= 24);

  for (guint y = margin; y + margin < h; y++) {
    for (guint x = margin; x + margin < w; x++) {
      gsize idx = (gsize)y * w + x;
      gint64 m = mag[idx];
      if (m < mag_floor)
        continue;

      /* On assembled swipe images, ignore artificial canvas-border edges
       * adjacent to pure-black (0) padding pixels so real ridge features
       * aren't crowded out. */
      if (filter_zero_bg) {
        gboolean near_bg = FALSE;
        for (gint dy = -3; dy <= 3 && !near_bg; dy++)
          for (gint dx = -3; dx <= 3; dx++)
            if (gray[(gsize)((gint)y + dy) * w + ((gint)x + dx)] < 4) {
              near_bg = TRUE;
              break;
            }
        if (near_bg)
          continue;
      }

      /* Strict-or-tie break 8-neighbour local maximum. */
      if (m < mag[idx - 1] || m <= mag[idx + 1] ||
          m < mag[idx - w] || m <= mag[idx + w] ||
          m < mag[idx - w - 1] || m < mag[idx - w + 1] ||
          m <= mag[idx + w - 1] || m <= mag[idx + w + 1])
        continue;

      /* Smooth orientation tensor over 3x3 neighbourhood to suppress noise. */
      gint64 sum_c = 0, sum_a = 0;
      for (gint dy = -1; dy <= 1; dy++) {
        for (gint dx = -1; dx <= 1; dx++) {
          gsize ni = (gsize)((gint)y + dy) * w + ((gint)x + dx);
          sum_c += cross[ni];
          sum_a += aniso[ni];
        }
      }
      gint32 t_ang = goodix_enclave_atan2 (
        (gint32)CLAMP (sum_c >> 4, G_MININT32 / 2, G_MAXINT32 / 2),
        (gint32)CLAMP (sum_a >> 4, G_MININT32 / 2, G_MAXINT32 / 2));
      gint32 ridge_ang = t_ang / 2; /* Q12 in [-0x1922, 0x1922] */

      EnclaveCand cand;
      cand.x = x;
      cand.y = y;
      cand.angle = ridge_ang;
      cand.score = (guint)MIN (m, (gint64)G_MAXUINT32);
      g_array_append_val (cands, cand);
    }
  }

  g_array_sort_with_data (cands, cmp_cand, NULL);

  /* Adaptive NMS radius so small frames still keep enough keypoints. */
  gint nms_r = (w >= 96 && h >= 48) ? ENCLAVE_NMS_RADIUS : 4;
  gint nms_r2 = nms_r * nms_r;

  guint found = 0;
  for (guint pass = 0; pass < 2 && found < GOODIX_ENCLAVE_MAX_FEATURES; pass++) {
    gint r2 = (pass == 0) ? nms_r2 : 4;
    for (guint i = 0; i < cands->len && found < GOODIX_ENCLAVE_MAX_FEATURES; i++) {
      const EnclaveCand *cand = &g_array_index (cands, EnclaveCand, i);
      gboolean too_close = FALSE;
      for (guint k = 0; k < found; k++) {
        gint dx = (gint)(out[k].x >> 8) - (gint)cand->x;
        gint dy = (gint)(out[k].y >> 8) - (gint)cand->y;
        if (dx * dx + dy * dy < r2) {
          too_close = TRUE;
          break;
        }
      }
      if (too_close)
        continue;

      GoodixEnclaveFeature *rec = &out[found++];
      memset (rec, 0, sizeof (*rec));
      /* Q8 coordinates quantized to 1/16 px without wrapping past 256 px. */
      rec->x = (((cand->x << 8) + 8u) & 0xfffffff0u);
      rec->y = (((cand->y << 8) + 8u) & 0xfffffff0u);
      rec->orientation = (guint16)(gint16)cand->angle;
      guint q = (guint)sqrt ((gdouble)cand->score);
      rec->quality = (guint16)MIN (q, 0xffffu);

      gsize idx = (gsize)cand->y * w + cand->x;
      rec->field_0c = (guint32)cross[idx];
      rec->field_10 = (guint32)aniso[idx];

      gdouble rad = (gdouble)cand->angle / 4096.0;
      gdouble c = cos (rad);
      gdouble s = sin (rad);
      gint8 fine[16], coarse[16];
      guint32 c_fine = build_patch_4x4 (gray, w, h, cand->x, cand->y, c, s, 2.0, fine);
      guint32 c_coarse = build_patch_4x4 (gray, w, h, cand->x, cand->y, c, s, 5.0, coarse);
      store_patch_fine (rec, fine);
      store_patch_coarse (rec, coarse);
      rec->field_34 = (c_fine & 0xffffu) | ((c_coarse & 0xffffu) << 16);
    }
    /* Only run relaxed second pass if the primary pass had too few points. */
    if (found >= 16)
      break;
  }

  g_array_free (cands, TRUE);
  qsort (out, found, sizeof (GoodixEnclaveFeature), cmp_feature_qsort);
  *count_out = found;
  return TRUE;
}

/* ---- Template: subtemplate set + TLV pack/unpack ---- */
struct _GoodixEnclaveTemplate {
  guint count; /* subtemplates */
  GoodixEnclaveFeature **subs;
  guint *sub_counts;
};

guint
goodix_enclave_template_count (const GoodixEnclaveTemplate *t)
{
  return t ? t->count : 0;
}

guint
goodix_enclave_template_sub_count (const GoodixEnclaveTemplate *t, guint idx)
{
  return (t && idx < t->count) ? t->sub_counts[idx] : 0;
}

gboolean
goodix_enclave_enroll (const guint16 *frames, guint frame_count, guint w, guint h,
                       GoodixEnclaveTemplate **out, GError **error)
{
  if (frame_count < GOODIX_ENCLAVE_ENROLL_MIN_FRAMES ||
      frame_count > GOODIX_ENCLAVE_ENROLL_MAX_FRAMES) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                 "enclave enroll requires 12-16 frames");
    return FALSE;
  }
  GoodixEnclaveTemplate *tpl = g_new0 (GoodixEnclaveTemplate, 1);
  tpl->count = frame_count;
  tpl->subs = g_new (GoodixEnclaveFeature *, frame_count);
  tpl->sub_counts = g_new (guint, frame_count);
  for (guint f = 0; f < frame_count; f++) {
    tpl->subs[f] = g_new0 (GoodixEnclaveFeature, GOODIX_ENCLAVE_MAX_FEATURES);
    GError *e = NULL;
    if (!goodix_enclave_extract_features (frames + (gsize)f * w * h, w, h,
                                          tpl->subs[f], &tpl->sub_counts[f], &e)) {
      g_clear_error (&e);
      tpl->sub_counts[f] = 0;
    }
  }
  *out = tpl;
  return TRUE;
}

void
goodix_enclave_template_free (GoodixEnclaveTemplate *tpl)
{
  if (!tpl) return;
  for (guint i = 0; i < tpl->count; i++) g_free (tpl->subs[i]);
  g_free (tpl->subs);
  g_free (tpl->sub_counts);
  g_free (tpl);
}

/* ---- FUN_18002ea60: orientation residual wrap + 9-bin modal recenter ---- */
static gint16
wrap_angle_q12 (gint32 d, gint32 range)
{
  gint32 period = range * 2;
  if (d > range)
    d -= period;
  else if (d < -range)
    d += period;
  return (gint16)d;
}

static void
enclave_recenter_residuals (gint16 *residuals, guint count, gboolean half_pi_mode)
{
  if (count == 0)
    return;
  gint32 range = half_pi_mode ? ENCLAVE_HALF_PI_Q12 : ENCLAVE_PI_Q12;
  gint hist[9] = { 0 };
  for (guint i = 0; i < count; i++) {
    gint bin = ((gint)(residuals[i] + range) * 9) / (range * 2);
    if (bin < 0) bin = 0;
    if (bin > 8) bin = 8;
    hist[bin]++;
  }
  gint best_bin = 0;
  for (gint b = 1; b < 9; b++)
    if (hist[b] > hist[best_bin])
      best_bin = b;
  gint offset = ((best_bin - 4) * range * 2 + 4) / 9;
  for (guint i = 0; i < count; i++)
    residuals[i] = wrap_angle_q12 ((gint32)residuals[i] - offset, range);
}

/* ---- FUN_18002fd30: iterative farthest-from-mean outlier filter ---- */
static void
enclave_filter_correspondences (const gint16 *residuals, gint *keep, guint count,
                                gint tight_gate, gint reject_gate)
{
  for (guint i = 0; i < count; i++)
    keep[i] = 1;

  for (gint iter = 0; iter < 0x1f; iter++) {
    gint sum = 0, n = 0;
    for (guint i = 0; i < count; i++)
      if (keep[i]) { sum += residuals[i]; n++; }
    if (n == 0)
      return;
    gint mean = ((n >> 1) + sum) / n;
    gint worst = -1, worst_delta = -1;
    for (guint i = 0; i < count; i++) {
      if (!keep[i]) continue;
      gint d = (gint)residuals[i] - mean;
      if (d < 0) d = -d;
      if (d > worst_delta) { worst_delta = d; worst = (gint)i; }
    }
    if (worst < 0)
      return;
    keep[worst] = 0;
    /* Recompute mean after dropping worst, matching FUN_18002fd30. */
    sum = 0; n = 0;
    for (guint i = 0; i < count; i++)
      if (keep[i]) { sum += residuals[i]; n++; }
    if (n == 0) {
      keep[worst] = 1;
      return;
    }
    mean = ((n >> 1) + sum) / n;
    gint d = (gint)residuals[worst] - mean;
    if (d < 0) d = -d;
    if (d <= tight_gate) {
      keep[worst] = 1;
      return;
    }
    if (d >= reject_gate) {
      keep[worst] = 1;
      return;
    }
  }
}

/* ---- Descriptor + orientation + pairwise geometric matcher ---- */
static gdouble
feature_similarity (const GoodixEnclaveFeature *a, const GoodixEnclaveFeature *b)
{
  gint8 af[16], bf[16], ac[16], bc[16];
  load_patch_fine (a, af);
  load_patch_fine (b, bf);
  load_patch_coarse (a, ac);
  load_patch_coarse (b, bc);

  gboolean has_fine = ((a->field_34 & 0xffffu) != 0) && ((b->field_34 & 0xffffu) != 0);
  gboolean has_coarse = ((a->field_34 >> 16) != 0) && ((b->field_34 >> 16) != 0);

  if (has_fine && has_coarse)
    return 0.5 * patch_sim_pi_inv (af, bf) + 0.5 * patch_sim_pi_inv (ac, bc);
  if (has_fine)
    return patch_sim_pi_inv (af, bf);
  if (has_coarse)
    return patch_sim_pi_inv (ac, bc);
  return 0.0;
}

typedef struct {
  guint   ia;
  guint   ib;
  gdouble sim;
} MatchPair;

static int
cmp_pair_desc_qsort (const void *a, const void *b)
{
  const MatchPair *pa = a;
  const MatchPair *pb = b;
  if (pb->sim > pa->sim) return 1;
  if (pb->sim < pa->sim) return -1;
  return 0;
}

static gdouble
score_subtemplate (const GoodixEnclaveFeature *a, guint na,
                   const GoodixEnclaveFeature *b, guint nb)
{
  if (na < 4 || nb < 4)
    return 0.0;

  /* 1. Mutual-best descriptor pairing (invariant to translation/pi-flip). */
  gint best_b_for_a[GOODIX_ENCLAVE_MAX_FEATURES];
  gdouble best_sim_a[GOODIX_ENCLAVE_MAX_FEATURES];
  gint best_a_for_b[GOODIX_ENCLAVE_MAX_FEATURES];
  gdouble best_sim_b[GOODIX_ENCLAVE_MAX_FEATURES];

  guint ca = MIN (na, GOODIX_ENCLAVE_MAX_FEATURES);
  guint cb = MIN (nb, GOODIX_ENCLAVE_MAX_FEATURES);
  for (guint i = 0; i < ca; i++) { best_b_for_a[i] = -1; best_sim_a[i] = ENCLAVE_MIN_SIM; }
  for (guint j = 0; j < cb; j++) { best_a_for_b[j] = -1; best_sim_b[j] = ENCLAVE_MIN_SIM; }

  for (guint i = 0; i < ca; i++) {
    for (guint j = 0; j < cb; j++) {
      gdouble s = feature_similarity (&a[i], &b[j]);
      if (s > best_sim_a[i]) { best_sim_a[i] = s; best_b_for_a[i] = (gint)j; }
      if (s > best_sim_b[j]) { best_sim_b[j] = s; best_a_for_b[j] = (gint)i; }
    }
  }

  MatchPair pairs[GOODIX_ENCLAVE_MAX_FEATURES];
  guint n_pairs = 0;
  for (guint i = 0; i < ca; i++) {
    gint j = best_b_for_a[i];
    if (j >= 0 && best_a_for_b[j] == (gint)i) {
      pairs[n_pairs].ia = i;
      pairs[n_pairs].ib = (guint)j;
      pairs[n_pairs].sim = best_sim_a[i];
      n_pairs++;
    }
  }

  if (n_pairs < 4)
    return 0.0;

  /* Sort strongest descriptors first; evaluate up to 48 mutual-best pairs. */
  qsort (pairs, n_pairs, sizeof (MatchPair), cmp_pair_desc_qsort);
  if (n_pairs > 48)
    n_pairs = 48;

  /* 2. Orientation residual recentering (FUN_18002ea60, half_pi_mode=TRUE)
   *    + outlier filter (FUN_18002fd30). */
  gint16 residuals[48];
  gint keep[48];
  for (guint k = 0; k < n_pairs; k++) {
    gint32 oa = (gint16)a[pairs[k].ia].orientation;
    gint32 ob = (gint16)b[pairs[k].ib].orientation;
    residuals[k] = wrap_angle_q12 (oa - ob, ENCLAVE_HALF_PI_Q12);
  }
  enclave_recenter_residuals (residuals, n_pairs, TRUE);
  enclave_filter_correspondences (residuals, keep, n_pairs, 0x200, 0x3044);

  /* Require tight residual coherence around modal rotation. */
  MatchPair ori_pairs[48];
  guint n_ori = 0;
  gdouble dtheta_sum = 0.0;
  for (guint k = 0; k < n_pairs; k++) {
    if (keep[k] && ABS ((gint)residuals[k]) <= 0x400) { /* ~14.3 degrees */
      ori_pairs[n_ori++] = pairs[k];
      dtheta_sum += (gdouble)residuals[k];
    }
  }
  if (n_ori < 4)
    return 0.0;

  /* Recover the modal orientation offset (pi-periodic Q12 -> radians).
   * Recompute the 9-bin modal shift matching enclave_recenter_residuals() so
   * we can test signed 2D rotated-vector consistency for both theta and
   * theta + pi (180-degree ridge-orientation ambiguity). */
  gint hist[9] = { 0 };
  for (guint k = 0; k < n_pairs; k++) {
    gint32 oa = (gint16)a[pairs[k].ia].orientation;
    gint32 ob = (gint16)b[pairs[k].ib].orientation;
    gint16 raw_r = wrap_angle_q12 (oa - ob, ENCLAVE_HALF_PI_Q12);
    gint bin = ((gint)(raw_r + ENCLAVE_HALF_PI_Q12) * 9) / (ENCLAVE_HALF_PI_Q12 * 2);
    if (bin < 0) bin = 0;
    if (bin > 8) bin = 8;
    hist[bin]++;
  }
  gint best_bin = 0;
  for (gint bi = 1; bi < 9; bi++)
    if (hist[bi] > hist[best_bin])
      best_bin = bi;
  gint modal_offset = ((best_bin - 4) * ENCLAVE_HALF_PI_Q12 * 2 + 4) / 9;
  gdouble theta = ((gdouble)modal_offset + dtheta_sum / (gdouble)n_ori) *
                  (G_PI / (gdouble)ENCLAVE_PI_Q12);

  /* 3. Signed 2D rigid vector consistency (pi-ambiguous: theta and theta+pi).
   * Much stronger impostor rejection than scalar distance alone: with
   * MAX_FEATURES=96, NMS=6, pair cap=48, 0/6510 wrong-finger pairs reach 0.25
   * (live wrong fingers: 0.000) and 0/1400 noise pairs are nonzero. */
  guint best_inliers = 0;
  gdouble best_mean_sim = 0.0;

  for (gint flip = 0; flip < 2; flip++) {
    gdouble ang = theta + (flip ? G_PI : 0.0);
    gdouble cs = cos (ang);
    gdouble sn = sin (ang);

    for (guint seed = 0; seed < n_ori; seed++) {
      guint ia0 = ori_pairs[seed].ia;
      guint ib0 = ori_pairs[seed].ib;
      gdouble ax0 = a[ia0].x / 256.0, ay0 = a[ia0].y / 256.0;
      gdouble bx0 = b[ib0].x / 256.0, by0 = b[ib0].y / 256.0;
      guint inliers = 0;
      gdouble sim_sum = 0.0;

      for (guint k = 0; k < n_ori; k++) {
        guint ia = ori_pairs[k].ia;
        guint ib = ori_pairs[k].ib;
        gdouble dax = a[ia].x / 256.0 - ax0;
        gdouble day = a[ia].y / 256.0 - ay0;
        gdouble dbx = b[ib].x / 256.0 - bx0;
        gdouble dby = b[ib].y / 256.0 - by0;
        gdouble rbx = cs * dbx - sn * dby;
        gdouble rby = sn * dbx + cs * dby;
        gdouble ex = dax - rbx;
        gdouble ey = day - rby;
        gdouble err = sqrt (ex * ex + ey * ey);
        gdouble mag = sqrt (dax * dax + day * day);
        gdouble tol = MAX (4.0, 0.15 * mag);
        if (err <= tol) {
          inliers++;
          sim_sum += ori_pairs[k].sim;
        }
      }

      if (inliers > best_inliers ||
          (inliers == best_inliers && sim_sum > best_mean_sim * (gdouble)best_inliers)) {
        best_inliers = inliers;
        best_mean_sim = inliers ? (sim_sum / (gdouble)inliers) : 0.0;
      }
    }
  }

  if (best_inliers < 4)
    return 0.0;

  guint denom = MIN (32u, MIN (ca, cb));
  gdouble inlier_ratio = denom ? ((gdouble)best_inliers / (gdouble)denom) : 0.0;
  gdouble count_factor = MIN (1.0, (gdouble)best_inliers / 10.0);
  gdouble score = (0.55 * inlier_ratio + 0.45 * best_mean_sim) * count_factor;
  if (score < 0.0) score = 0.0;
  if (score > 1.0) score = 1.0;
  return score;
}

gdouble
goodix_enclave_verify (const GoodixEnclaveTemplate *tpl, const guint16 *raw,
                       guint w, guint h)
{
  if (!tpl || !raw)
    return 0.0;
  GoodixEnclaveFeature probe[GOODIX_ENCLAVE_MAX_FEATURES];
  guint np = 0;
  GError *e = NULL;
  if (!goodix_enclave_extract_features (raw, w, h, probe, &np, &e)) {
    g_clear_error (&e);
    return 0.0;
  }
  return goodix_enclave_match_features (tpl, probe, np);
}

GoodixEnclaveTemplate *
goodix_enclave_template_from_features (const GoodixEnclaveFeature *feats,
                                       guint count)
{
  GoodixEnclaveTemplate *tpl = g_new0 (GoodixEnclaveTemplate, 1);
  tpl->count = 1;
  tpl->subs = g_new (GoodixEnclaveFeature *, 1);
  tpl->sub_counts = g_new (guint, 1);
  tpl->subs[0] = g_new0 (GoodixEnclaveFeature, count ? count : 1);
  if (count)
    memcpy (tpl->subs[0], feats, count * sizeof (GoodixEnclaveFeature));
  tpl->sub_counts[0] = count;
  return tpl;
}

GoodixEnclaveProbe *
goodix_enclave_probe_new (void)
{
  return g_new0 (GoodixEnclaveProbe, 1);
}

void
goodix_enclave_probe_free (GoodixEnclaveProbe *p)
{
  if (p) {
    g_free (p->packed_template);
    g_free (p);
  }
}

const GoodixEnclaveFeature *
goodix_enclave_template_features (const GoodixEnclaveTemplate *tpl, guint *count_out)
{
  if (!tpl || tpl->count == 0)
    return NULL;
  if (count_out)
    *count_out = tpl->sub_counts[0];
  return tpl->subs[0];
}

gdouble
goodix_enclave_match_features (const GoodixEnclaveTemplate *tpl,
                               const GoodixEnclaveFeature *feats, guint count)
{
  if (!tpl || !feats || count < 4)
    return 0.0;
  gdouble best = 0.0;
  for (guint i = 0; i < tpl->count; i++) {
    gdouble s = score_subtemplate (tpl->subs[i], tpl->sub_counts[i], feats, count);
    if (s > best)
      best = s;
  }
  return best;
}

static guint32
crc32_ieee (const guint8 *data, guint32 len)
{
  guint32 crc = 0xffffffffu;
  for (guint32 i = 0; i < len; i++) {
    crc ^= data[i];
    for (gint b = 0; b < 8; b++)
      crc = (crc & 1) ? (crc >> 1) ^ 0xedb88320u : crc >> 1;
  }
  return crc ^ 0xffffffffu;
}

GBytes *
goodix_enclave_template_pack (const GoodixEnclaveTemplate *tpl, GError **error)
{
  if (!tpl) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "null template");
    return NULL;
  }
  GByteArray *ba = g_byte_array_new ();
  guint8 hdr[2] = { 0x87, 0x00 };
  g_byte_array_append (ba, hdr, 2);

  struct { guint8 tag; guint32 val; } tags[] = {
    { 0x86, 0x2dcef5 }, { 0x81, 0x2dcef5 }, { 0x98, 9 }, { 0x9a, 0 },
    { 0x9b, 0 }, { 0x91, tpl->count }, { 0x97, 0 }, { 0x92, 0 },
    { 0x9e, 0 }, { 0x9f, 0 }, { 0x9c, 0 }, { 0x9d, 0 }, { 0xfa, 0 }, { 0xfb, 0 },
  };
  for (guint i = 0; i < G_N_ELEMENTS (tags); i++) {
    guint8 b[5] = {
      tags[i].tag,
      (guint8)tags[i].val,
      (guint8)(tags[i].val >> 8),
      (guint8)(tags[i].val >> 16),
      (guint8)(tags[i].val >> 24),
    };
    g_byte_array_append (ba, b, 5);
  }
  for (guint s = 0; s < tpl->count; s++) {
    guint8 t = 0x96;
    g_byte_array_append (ba, &t, 1);
    for (guint f = 0; f < tpl->sub_counts[s]; f++) {
      guint8 rec[56];
      memcpy (rec, &tpl->subs[s][f], sizeof (GoodixEnclaveFeature));
      g_byte_array_append (ba, rec, 56);
    }
    guint8 tag93 = 0x93;
    g_byte_array_append (ba, &tag93, 1);
  }
  guint32 crc = crc32_ieee (ba->data, ba->len);
  guint8 cb[4] = {
    (guint8)crc,
    (guint8)(crc >> 8),
    (guint8)(crc >> 16),
    (guint8)(crc >> 24),
  };
  g_byte_array_append (ba, cb, 4);
  GBytes *out = g_bytes_new (ba->data, ba->len);
  g_byte_array_free (ba, TRUE);
  return out;
}

GoodixEnclaveTemplate *
goodix_enclave_template_unpack (GBytes *bytes, GError **error)
{
  gsize size = bytes ? g_bytes_get_size (bytes) : 0;
  if (!bytes || size < 10) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "template too short");
    return NULL;
  }
  const guint8 *d = g_bytes_get_data (bytes, NULL);
  if (d[0] != 0x87) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "bad template magic");
    return NULL;
  }
  gsize payload_end = size - 4;
  guint32 stored = (guint32)d[payload_end] |
                   ((guint32)d[payload_end + 1] << 8) |
                   ((guint32)d[payload_end + 2] << 16) |
                   ((guint32)d[payload_end + 3] << 24);
  if (crc32_ieee (d, (guint32)payload_end) != stored) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "template CRC mismatch");
    return NULL;
  }

  /* Pass 1: read 5-byte header TLV tags until first 0x96 subtemplate marker. */
  guint count = 0;
  gsize pos = 2;
  while (pos < payload_end && d[pos] != 0x96) {
    if (pos + 5 > payload_end) {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "truncated template header");
      return NULL;
    }
    guint8 tag = d[pos];
    guint32 val = (guint32)d[pos + 1] |
                  ((guint32)d[pos + 2] << 8) |
                  ((guint32)d[pos + 3] << 16) |
                  ((guint32)d[pos + 4] << 24);
    if (tag == 0x91)
      count = val;
    pos += 5;
  }

  if (count > ENCLAVE_MAX_SUBTPL) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "subtemplate count out of range");
    return NULL;
  }

  GoodixEnclaveTemplate *tpl = g_new0 (GoodixEnclaveTemplate, 1);
  tpl->count = count;
  tpl->subs = g_new0 (GoodixEnclaveFeature *, count ? count : 1);
  tpl->sub_counts = g_new0 (guint, count ? count : 1);

  /* Pass 2: parse count subtemplates framed by 1-byte 0x96 .. N*56 .. 1-byte 0x93. */
  for (guint si = 0; si < count; si++) {
    if (pos >= payload_end || d[pos] != 0x96) {
      goodix_enclave_template_free (tpl);
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                   "missing 0x96 marker for subtemplate %u", si);
      return NULL;
    }
    pos += 1;
    gsize start = pos;
    gsize p = start;
    while (p < payload_end && d[p] != 0x93) {
      if (p + 56 > payload_end) {
        goodix_enclave_template_free (tpl);
        g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                     "truncated subtemplate %u", si);
        return NULL;
      }
      p += 56;
    }
    if (p >= payload_end || d[p] != 0x93) {
      goodix_enclave_template_free (tpl);
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                   "missing 0x93 terminator for subtemplate %u", si);
      return NULL;
    }
    guint n = (guint)((p - start) / 56);
    if (n > GOODIX_ENCLAVE_MAX_FEATURES)
      n = GOODIX_ENCLAVE_MAX_FEATURES;
    tpl->subs[si] = g_new0 (GoodixEnclaveFeature, n ? n : 1);
    if (n > 0)
      memcpy (tpl->subs[si], d + start, n * sizeof (GoodixEnclaveFeature));
    tpl->sub_counts[si] = n;
    pos = p + 1; /* 0x93 is a 1-byte terminator */
  }
  return tpl;
}
