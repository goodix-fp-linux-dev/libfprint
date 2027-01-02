/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "goodix-touch-internal.h"
#include <gio/gio.h>
#include <math.h>
#include <string.h>

static const guint8 GT_MAGIC[8] = { 'G', 'X', 'T', 'C', 'H', '0', '1', 0 };
#define GT_TPL_VERSION 1u

guint32
goodix_touch_crc32 (const guint8 *data, gsize len)
{
  guint32 crc = 0xffffffffu;
  for (gsize i = 0; i < len; i++) {
    crc ^= data[i];
    for (gint b = 0; b < 8; b++)
      crc = (crc & 1u) ? (crc >> 1) ^ 0xedb88320u : (crc >> 1);
  }
  return crc ^ 0xffffffffu;
}

GoodixTouchTemplate *
goodix_touch_template_new (const GoodixTouchProfile *profile,
                           const GoodixTouchOptions *opts)
{
  g_return_val_if_fail (profile != NULL, NULL);
  GoodixTouchTemplate *tpl = g_new0 (GoodixTouchTemplate, 1);
  tpl->profile = *profile;
  tpl->opts = opts ? *opts : goodix_touch_default_options ();
  tpl->subs = g_ptr_array_new_with_free_func ((GDestroyNotify)goodix_touch_probe_free);
  tpl->relations = g_array_new (FALSE, FALSE, sizeof (GoodixTouchRelation));
  return tpl;
}

void
goodix_touch_template_free (GoodixTouchTemplate *tpl)
{
  if (!tpl) return;
  g_clear_pointer (&tpl->subs, g_ptr_array_unref);
  g_clear_pointer (&tpl->relations, g_array_unref);
  g_free (tpl);
}

guint
goodix_touch_template_count (const GoodixTouchTemplate *tpl)
{
  return (tpl && tpl->subs) ? tpl->subs->len : 0;
}

guint
goodix_touch_template_relation_count (const GoodixTouchTemplate *tpl)
{
  return (tpl && tpl->relations) ? tpl->relations->len : 0;
}

gboolean
goodix_touch_template_add_probe (GoodixTouchTemplate     *tpl,
                                 const GoodixTouchProbe  *probe,
                                 gboolean                 reject_duplicates,
                                 GoodixTouchEnrollResult *result)
{
  GoodixTouchEnrollResult r = { 0 };
  if (!tpl || !probe || probe->profile_id != tpl->profile.profile_id ||
      tpl->subs->len >= MIN (tpl->profile.gallery_cap, GOODIX_TOUCH_MAX_SUBTPL)) {
    if (result) *result = r;
    return FALSE;
  }

  g_autoptr(GArray) new_rels = g_array_new (FALSE, FALSE, sizeof (GoodixTouchRelation));
  guint new_idx = tpl->subs->len;

  for (guint i = 0; i < new_idx; i++) {
    const GoodixTouchProbe *ex = g_ptr_array_index (tpl->subs, i);
    GoodixTouchMatchDetail d;
    goodix_touch_match_probes (&tpl->profile, &tpl->opts, ex, probe, &d);
    if (d.score > r.max_existing_score)
      r.max_existing_score = d.score;
    if (d.overlap_ratio > r.max_existing_overlap)
      r.max_existing_overlap = d.overlap_ratio;
    if (d.inliers >= 4 && d.overlap_ratio >= tpl->profile.min_overlap_ratio) {
      GoodixTouchRelation rel = {
        .a = (guint16)i,
        .b = (guint16)new_idx,
        .inliers = (guint16)d.inliers,
        .overlap_ratio = d.overlap_ratio,
        .score = d.score,
      };
      memcpy (rel.transform, d.transform, sizeof (rel.transform));
      g_array_append_val (new_rels, rel);
    }
  }

  if (new_idx > 0 &&
      r.max_existing_score >= tpl->profile.enroll_dup_score &&
      r.max_existing_overlap >= tpl->profile.enroll_dup_overlap) {
    r.is_duplicate = TRUE;
    if (reject_duplicates) {
      r.accepted = FALSE;
      r.sub_count = tpl->subs->len;
      if (result) *result = r;
      return FALSE;
    }
  }

  g_ptr_array_add (tpl->subs, goodix_touch_probe_copy (probe));
  if (new_rels->len > 0)
    g_array_append_vals (tpl->relations, new_rels->data, new_rels->len);

  r.accepted = TRUE;
  r.sub_count = tpl->subs->len;
  if (result) *result = r;
  return TRUE;
}

gboolean
goodix_touch_template_match (const GoodixTouchTemplate *tpl,
                             const GoodixTouchOptions  *opts,
                             const GoodixTouchProbe    *probe,
                             GoodixTouchMatchDetail    *detail)
{
  GoodixTouchMatchDetail best;
  memset (&best, 0, sizeof (best));
  best.best_sub = -1;

  if (!tpl || !probe || probe->profile_id != tpl->profile.profile_id) {
    if (detail) *detail = best;
    return FALSE;
  }

  const GoodixTouchOptions *use_opts = opts ? opts : &tpl->opts;
  for (guint i = 0; i < tpl->subs->len; i++) {
    const GoodixTouchProbe *ex = g_ptr_array_index (tpl->subs, i);
    GoodixTouchMatchDetail cur;
    goodix_touch_match_probes (&tpl->profile, use_opts, ex, probe, &cur);
    if (cur.score > best.score) {
      best = cur;
      best.best_sub = (gint)i;
    }
  }
  best.is_match = (best.score >= tpl->profile.accept_threshold);
  if (detail) *detail = best;
  return best.is_match;
}

gboolean
goodix_touch_template_match_tpl (const GoodixTouchOptions  *opts,
                                 const GoodixTouchTemplate *gallery_tpl,
                                 const GoodixTouchTemplate *probe_tpl,
                                 GoodixTouchMatchDetail    *detail)
{
  if (!gallery_tpl || !probe_tpl || probe_tpl->subs->len < 1)
    {
      if (detail)
        memset (detail, 0, sizeof (*detail));
      return FALSE;
    }
  return goodix_touch_template_match (gallery_tpl, opts,
                                      g_ptr_array_index (probe_tpl->subs, 0),
                                      detail);
}

gboolean
goodix_touch_template_maybe_study (GoodixTouchTemplate          *tpl,
                                   const GoodixTouchProbe       *probe,
                                   const GoodixTouchMatchDetail *match,
                                   gdouble                       min_study_score,
                                   gdouble                       max_dup_overlap)
{
  if (!tpl || !probe || !match || !match->is_match)
    return FALSE;
  if (match->score < min_study_score)
    return FALSE;
  if (match->overlap_ratio > max_dup_overlap)
    return FALSE;
  if (tpl->subs->len >= MIN (tpl->profile.gallery_cap, GOODIX_TOUCH_MAX_SUBTPL))
    return FALSE;
  return goodix_touch_template_add_probe (tpl, probe, FALSE, NULL);
}

static void
append_u16 (GByteArray *ba, guint16 v)
{
  guint8 b[2] = { (guint8)v, (guint8)(v >> 8) };
  g_byte_array_append (ba, b, 2);
}

static void
append_u32 (GByteArray *ba, guint32 v)
{
  guint8 b[4] = { (guint8)v, (guint8)(v >> 8), (guint8)(v >> 16), (guint8)(v >> 24) };
  g_byte_array_append (ba, b, 4);
}

static guint16
read_u16 (const guint8 *p)
{
  return (guint16)p[0] | ((guint16)p[1] << 8);
}

static guint32
read_u32 (const guint8 *p)
{
  return (guint32)p[0] | ((guint32)p[1] << 8) |
         ((guint32)p[2] << 16) | ((guint32)p[3] << 24);
}

GBytes *
goodix_touch_probe_pack (const GoodixTouchProfile *profile,
                         const GoodixTouchOptions *opts,
                         const GoodixTouchProbe   *probe,
                         GError                  **error)
{
  g_autoptr(GoodixTouchTemplate) tpl = NULL;

  if (!profile || !probe)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "null profile or probe");
      return NULL;
    }
  tpl = goodix_touch_template_new (profile, opts);
  if (!goodix_touch_template_add_probe (tpl, probe, FALSE, NULL))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "probe profile mismatch");
      return NULL;
    }
  return goodix_touch_template_pack (tpl, error);
}

GBytes *
goodix_touch_template_pack (const GoodixTouchTemplate *tpl, GError **error)
{
  if (!tpl) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "null template");
    return NULL;
  }

  GByteArray *ba = g_byte_array_new ();
  g_byte_array_append (ba, GT_MAGIC, sizeof (GT_MAGIC));
  append_u32 (ba, GT_TPL_VERSION);
  append_u32 (ba, tpl->profile.profile_id);
  append_u16 (ba, (guint16)tpl->profile.width);
  append_u16 (ba, (guint16)tpl->profile.height);
  append_u16 (ba, (guint16)tpl->subs->len);
  append_u16 (ba, (guint16)tpl->relations->len);

  for (guint i = 0; i < tpl->subs->len; i++) {
    const GoodixTouchProbe *p = g_ptr_array_index (tpl->subs, i);
    append_u16 (ba, (guint16)p->quality);
    append_u16 (ba, (guint16)p->coverage);
    append_u16 (ba, (guint16)p->count);
    append_u16 (ba, (guint16)p->map.step);
    append_u16 (ba, (guint16)p->map.mw);
    append_u16 (ba, (guint16)p->map.mh);
    append_u32 (ba, p->map.nbytes);
    append_u32 (ba, p->map.valid_count);
    if (p->count > 0)
      g_byte_array_append (ba, (const guint8 *)p->feats,
                           p->count * sizeof (GoodixTouchFeature));
    if (p->map.nbytes > 0) {
      g_byte_array_append (ba, p->map.ridge_bits, p->map.nbytes);
      g_byte_array_append (ba, p->map.secondary_bits, p->map.nbytes);
      g_byte_array_append (ba, p->map.valid_bits, p->map.nbytes);
    }
  }

  if (tpl->relations->len > 0)
    g_byte_array_append (ba, (const guint8 *)tpl->relations->data,
                         tpl->relations->len * sizeof (GoodixTouchRelation));

  guint32 crc = goodix_touch_crc32 (ba->data, ba->len);
  append_u32 (ba, crc);
  return g_byte_array_free_to_bytes (ba);
}

GoodixTouchTemplate *
goodix_touch_template_unpack (GBytes                   *bytes,
                              const GoodixTouchProfile *expected_profile,
                              GError                  **error)
{
  gsize len = bytes ? g_bytes_get_size (bytes) : 0;
  if (!bytes || len < 28) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "template too short");
    return NULL;
  }
  const guint8 *d = g_bytes_get_data (bytes, NULL);
  if (memcmp (d, GT_MAGIC, sizeof (GT_MAGIC)) != 0) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "bad GXTCH01 magic");
    return NULL;
  }
  gsize body_end = len - 4;
  if (goodix_touch_crc32 (d, body_end) != read_u32 (d + body_end)) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "GXTCH01 CRC mismatch");
    return NULL;
  }
  guint32 ver = read_u32 (d + 8);
  guint32 pid = read_u32 (d + 12);
  guint16 w = read_u16 (d + 16);
  guint16 h = read_u16 (d + 18);
  guint16 sub_n = read_u16 (d + 20);
  guint16 rel_n = read_u16 (d + 22);
  if (ver != GT_TPL_VERSION || sub_n > GOODIX_TOUCH_MAX_SUBTPL ||
      w < 8 || h < 8 || w > 1024 || h > 1024 ||
      rel_n > (guint32)sub_n * (guint32)sub_n) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "unsupported GXTCH01 header");
    return NULL;
  }
  if (expected_profile &&
      (pid != expected_profile->profile_id || w != expected_profile->width || h != expected_profile->height)) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "GXTCH01 profile mismatch");
    return NULL;
  }

  const GoodixTouchProfile *resolved = expected_profile ? expected_profile
                                       : goodix_touch_profile_by_id (pid);
  if (!resolved) {
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "unknown GXTCH01 profile_id");
    return NULL;
  }
  GoodixTouchProfile prof = *resolved;
  prof.profile_id = pid;
  prof.width = w;
  prof.height = h;
  GoodixTouchTemplate *tpl = goodix_touch_template_new (&prof, NULL);

  gsize pos = 24;
  for (guint i = 0; i < sub_n; i++) {
    if (body_end - pos < 20)
      goto truncated;
    GoodixTouchProbe *p = g_new0 (GoodixTouchProbe, 1);
    p->profile_id = pid;
    p->width = w;
    p->height = h;
    p->quality = read_u16 (d + pos);
    p->coverage = read_u16 (d + pos + 2);
    p->count = read_u16 (d + pos + 4);
    p->map.step = read_u16 (d + pos + 6);
    p->map.mw = read_u16 (d + pos + 8);
    p->map.mh = read_u16 (d + pos + 10);
    p->map.nbytes = read_u32 (d + pos + 12);
    p->map.valid_count = read_u32 (d + pos + 16);
    pos += 20;

    if (p->map.step < 1 || p->map.step > 8) {
      goodix_touch_probe_free (p);
      goto truncated;
    }
    guint exp_mw = (w + p->map.step - 1u) / p->map.step;
    guint exp_mh = (h + p->map.step - 1u) / p->map.step;
    gsize exp_nb = ((gsize)exp_mw * (gsize)exp_mh + 7u) >> 3;
    if (p->count > GOODIX_TOUCH_MAX_FEATURES ||
        p->map.mw != exp_mw || p->map.mh != exp_mh ||
        p->map.nbytes != exp_nb ||
        p->map.valid_count > (guint32)(exp_mw * exp_mh)) {
      goodix_touch_probe_free (p);
      goto truncated;
    }
    gsize feat_bytes = (gsize)p->count * sizeof (GoodixTouchFeature);
    gsize map_bytes = 3u * exp_nb;
    if (body_end - pos < feat_bytes + map_bytes) {
      goodix_touch_probe_free (p);
      goto truncated;
    }
    if (p->count > 0) {
      memcpy (p->feats, d + pos, feat_bytes);
      pos += feat_bytes;
    }
    if (p->map.nbytes > 0) {
      p->map.ridge_bits = g_malloc (p->map.nbytes);
      memcpy (p->map.ridge_bits, d + pos, p->map.nbytes); pos += p->map.nbytes;
      p->map.secondary_bits = g_malloc (p->map.nbytes);
      memcpy (p->map.secondary_bits, d + pos, p->map.nbytes); pos += p->map.nbytes;
      p->map.valid_bits = g_malloc (p->map.nbytes);
      memcpy (p->map.valid_bits, d + pos, p->map.nbytes); pos += p->map.nbytes;
    }
    g_ptr_array_add (tpl->subs, p);
  }

  gsize rel_bytes = (gsize)rel_n * sizeof (GoodixTouchRelation);
  if (body_end - pos < rel_bytes)
    goto truncated;
  if (rel_n > 0) {
    for (guint r = 0; r < rel_n; r++) {
      GoodixTouchRelation rel;
      memcpy (&rel, d + pos + (gsize)r * sizeof (rel), sizeof (rel));
      if (rel.a >= sub_n || rel.b >= sub_n ||
          !isfinite (rel.overlap_ratio) || !isfinite (rel.score))
        goto truncated;
      for (guint ti = 0; ti < 6; ti++)
        if (!isfinite (rel.transform[ti]))
          goto truncated;
      g_array_append_val (tpl->relations, rel);
    }
  }
  return tpl;

truncated:
  goodix_touch_template_free (tpl);
  g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "truncated GXTCH01 payload");
  return NULL;
}
