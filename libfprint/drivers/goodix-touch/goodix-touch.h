/* SPDX-License-Identifier: LGPL-2.1-or-later */
/*
 * Unified Goodix touch matcher (goodix-touch) — geometry-agnostic,
 * OpenCV-free matching engine combining the proven components of
 * goodix-enclave (27c6:55a2) and goodix-chicago (AlgoChicago.dll RE).
 *
 * Host-only template format (GXTCH01); not wire-compatible with Windows.
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

#define GOODIX_TOUCH_MAX_FEATURES 96u
#define GOODIX_TOUCH_MAX_SUBTPL   64u
#define GOODIX_TOUCH_PI_Q12       0x3244  /* pi * 4096 */
#define GOODIX_TOUCH_HALF_PI_Q12  0x1922  /* (pi/2) * 4096 */

typedef enum {
  GOODIX_TOUCH_PREP_ENCLAVE_BLUR = 0,
  GOODIX_TOUCH_PREP_LOCAL_CENTER = 1,
} GoodixTouchPrepMode;

typedef enum {
  GOODIX_TOUCH_DESC_PATCH_4X4    = 0, /* enclave pi-inv 4x4 fine+coarse */
  GOODIX_TOUCH_DESC_BINARY_PAIR  = 1, /* chicago-inspired 128-bit binary */
  GOODIX_TOUCH_DESC_HYBRID       = 2, /* fine 4x4 + binary pair */
} GoodixTouchDescMode;

typedef enum {
  GOODIX_TOUCH_CORR_MUTUAL_BEST  = 0, /* enclave mutual-best */
  GOODIX_TOUCH_CORR_RATIO_DEDUP  = 1, /* chicago ratio + spatial dedup */
  GOODIX_TOUCH_CORR_MUTUAL_RATIO = 2, /* mutual-best gated by ratio */
} GoodixTouchCorrMode;

typedef enum {
  GOODIX_TOUCH_ALIGN_RIGID       = 0, /* signed 2D rigid (theta, theta+pi) */
  GOODIX_TOUCH_ALIGN_AFFINE      = 1, /* rigid seed + bounded affine refit */
} GoodixTouchAlignMode;

typedef enum {
  GOODIX_TOUCH_VERIFY_GEOM_ONLY  = 0, /* keypoint geometry score only */
  GOODIX_TOUCH_VERIFY_DUAL_BITS  = 1, /* keypoint + dense ridge bit-planes */
} GoodixTouchVerifyMode;

typedef struct {
  GoodixTouchPrepMode   prep_mode;
  GoodixTouchDescMode   desc_mode;
  GoodixTouchCorrMode   corr_mode;
  GoodixTouchAlignMode  align_mode;
  GoodixTouchVerifyMode verify_mode;
  guint                 min_verify_inliers; /* 3 when dual-verified, else 4 */
  gboolean              refine_shift_1px;   /* micro-shift +/-1 on dense map */
  gdouble               ratio_threshold;    /* e.g. 0.92 for ratio modes */
  gdouble               min_desc_sim;       /* e.g. 0.45 for patch cosine */
} GoodixTouchOptions;

typedef struct {
  guint32      profile_id;
  const gchar *name;
  guint        width;
  guint        height;
  guint        border_margin;
  guint        nms_radius;
  guint        max_features;
  guint        pair_cap;
  guint        metric_step;        /* 1 or 2 for dense verification planes */
  guint        min_inliers;
  gdouble      min_overlap_ratio;  /* fraction of sensor valid area */
  gdouble      accept_threshold;
  guint        enroll_min_frames;
  guint        enroll_max_frames;
  guint        gallery_cap;        /* max subtemplates incl. study */
  gdouble      enroll_dup_overlap;
  gdouble      enroll_dup_score;
  gdouble      min_empty_mean;     /* 0.0 = unmeasured */
  gdouble      max_empty_std;      /* 0.0 = unmeasured */
} GoodixTouchProfile;

/* Built-in sensor profiles */
extern const GoodixTouchProfile GOODIX_TOUCH_PROFILE_55A2;
extern const GoodixTouchProfile GOODIX_TOUCH_PROFILE_55X4;
extern const GoodixTouchProfile GOODIX_TOUCH_PROFILE_5F10;
extern const GoodixTouchProfile GOODIX_TOUCH_PROFILE_GXFP5130;
extern const GoodixTouchProfile GOODIX_TOUCH_PROFILE_533C;
extern const GoodixTouchProfile GOODIX_TOUCH_PROFILE_53X5;
extern const GoodixTouchProfile GOODIX_TOUCH_PROFILE_511;
extern const GoodixTouchProfile GOODIX_TOUCH_PROFILE_5125;
extern const GoodixTouchProfile GOODIX_TOUCH_PROFILE_581A;
extern const GoodixTouchProfile GOODIX_TOUCH_PROFILE_53XD;
extern const GoodixTouchProfile GOODIX_TOUCH_PROFILE_5503;
extern const GoodixTouchProfile GOODIX_TOUCH_PROFILE_5E0A;

typedef struct _GoodixTouchProbe    GoodixTouchProbe;
typedef struct _GoodixTouchTemplate GoodixTouchTemplate;

typedef struct {
  gdouble  score;           /* fused [0, 1] match score */
  gdouble  geom_score;      /* keypoint geometric score [0, 1] */
  gdouble  ridge_score;     /* dense ridge-bit polarity score [0, 1] */
  gdouble  secondary_score; /* quantile bit-plane agreement [0, 1] */
  gdouble  overlap_ratio;   /* bidirectional valid overlap fraction */
  guint    inliers;
  gint     best_sub;
  gboolean is_match;
  gdouble  transform[6];    /* affine mapping probe -> best gallery sub */
} GoodixTouchMatchDetail;

typedef struct {
  gboolean accepted;
  gboolean is_duplicate;
  guint    sub_count;
  gdouble  max_existing_score;
  gdouble  max_existing_overlap;
} GoodixTouchEnrollResult;

/* Default options (dual-verified rigid+affine). */
GoodixTouchOptions goodix_touch_default_options (void);

/* Look up a built-in profile by profile_id (NULL if unknown). */
const GoodixTouchProfile *goodix_touch_profile_by_id (guint32 profile_id);

/* Pack a single-frame probe as a 1-subtemplate GXTCH01 GBytes blob. */
GBytes *goodix_touch_probe_pack (const GoodixTouchProfile *profile,
                                 const GoodixTouchOptions *opts,
                                 const GoodixTouchProbe   *probe,
                                 GError                  **error);

/* Exact CORDIC atan2 in Q12 (0x3244 = pi), matching goodix-enclave. */
gint32 goodix_touch_atan2_q12 (gint32 y, gint32 x);

/* Extract a single-frame touch probe from 12-bit or 8-bit-widened raw frame. */
GoodixTouchProbe *goodix_touch_extract_probe (const GoodixTouchProfile *profile,
                                              const GoodixTouchOptions *opts,
                                              const guint16            *raw_u16,
                                              GError                  **error);

/* Convenience helper for 8-bit frames (widens v << 4). */
GoodixTouchProbe *goodix_touch_extract_probe_u8 (const GoodixTouchProfile *profile,
                                                 const GoodixTouchOptions *opts,
                                                 const guint8             *gray_u8,
                                                 GError                  **error);

guint goodix_touch_probe_feature_count (const GoodixTouchProbe *probe);
gint  goodix_touch_probe_quality (const GoodixTouchProbe *probe);
gint  goodix_touch_probe_coverage (const GoodixTouchProbe *probe);
void  goodix_touch_probe_free (GoodixTouchProbe *probe);

/* Pairwise score between two single-frame probes. */
gboolean goodix_touch_match_probes (const GoodixTouchProfile *profile,
                                    const GoodixTouchOptions *opts,
                                    const GoodixTouchProbe   *gallery_probe,
                                    const GoodixTouchProbe   *live_probe,
                                    GoodixTouchMatchDetail   *detail);

/* Template lifecycle & relation-graph enrollment. */
GoodixTouchTemplate *goodix_touch_template_new (const GoodixTouchProfile *profile,
                                                const GoodixTouchOptions *opts);
void goodix_touch_template_free (GoodixTouchTemplate *tpl);
guint goodix_touch_template_count (const GoodixTouchTemplate *tpl);
guint goodix_touch_template_relation_count (const GoodixTouchTemplate *tpl);

gboolean goodix_touch_template_add_probe (GoodixTouchTemplate     *tpl,
                                          const GoodixTouchProbe  *probe,
                                          gboolean                 reject_duplicates,
                                          GoodixTouchEnrollResult *result);

/* Match live probe against an enrolled template. */
gboolean goodix_touch_template_match (const GoodixTouchTemplate *tpl,
                                      const GoodixTouchOptions  *opts,
                                      const GoodixTouchProbe    *probe,
                                      GoodixTouchMatchDetail    *detail);

/* Match first probe of @probe_tpl against all subtemplates of @gallery_tpl. */
gboolean goodix_touch_template_match_tpl (const GoodixTouchOptions  *opts,
                                          const GoodixTouchTemplate *gallery_tpl,
                                          const GoodixTouchTemplate *probe_tpl,
                                          GoodixTouchMatchDetail    *detail);

/* Optional bounded adaptive study (caller decides policy threshold). */
gboolean goodix_touch_template_maybe_study (GoodixTouchTemplate           *tpl,
                                            const GoodixTouchProbe        *probe,
                                            const GoodixTouchMatchDetail  *match,
                                            gdouble                        min_study_score,
                                            gdouble                        max_dup_overlap);

/* Host-only GXTCH01 TLV serialization with IEEE CRC-32. */
GBytes *goodix_touch_template_pack (const GoodixTouchTemplate *tpl,
                                    GError                   **error);
GoodixTouchTemplate *goodix_touch_template_unpack (GBytes                    *bytes,
                                                   const GoodixTouchProfile  *expected_profile,
                                                   GError                   **error);

G_DEFINE_AUTOPTR_CLEANUP_FUNC (GoodixTouchProbe, goodix_touch_probe_free)
G_DEFINE_AUTOPTR_CLEANUP_FUNC (GoodixTouchTemplate, goodix_touch_template_free)

G_END_DECLS
