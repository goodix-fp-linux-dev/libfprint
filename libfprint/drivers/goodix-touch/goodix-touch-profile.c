/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "goodix-touch.h"

/* Sensor profiles derived from repo driver headers.
 * Only 55a2 has measured empty-sensor cache bounds and live corpus tuning;
 * other profiles carry sensible geometry defaults awaiting hardware data. */

const GoodixTouchProfile GOODIX_TOUCH_PROFILE_55A2 = {
  .profile_id        = 0x55a20001u,
  .name              = "goodix55a2",
  .width             = 168,
  .height            = 48,
  .border_margin     = 4,
  .nms_radius        = 6,
  .max_features      = 96,
  .pair_cap          = 48,
  .metric_step       = 2,
  .min_inliers       = 4,
  .min_overlap_ratio = 0.18,
  .accept_threshold  = 0.25,
  .enroll_min_frames = 12,
  .enroll_max_frames = 16,
  .gallery_cap       = 32,
  .enroll_dup_overlap = 0.85,
  .enroll_dup_score  = 0.78,
  .min_empty_mean    = 1900.0,
  .max_empty_std     = 210.0,
};

/* goodix55x4 crops 56x176 -> 48x168 and rotates to 168x48 stripe. */
const GoodixTouchProfile GOODIX_TOUCH_PROFILE_55X4 = {
  .profile_id        = 0x55e40001u,
  .name              = "goodix55x4",
  .width             = 168,
  .height            = 48,
  .border_margin     = 4,
  .nms_radius        = 6,
  .max_features      = 96,
  .pair_cap          = 48,
  .metric_step       = 2,
  .min_inliers       = 4,
  .min_overlap_ratio = 0.18,
  .accept_threshold  = 0.30,
  .enroll_min_frames = 12,
  .enroll_max_frames = 16,
  .gallery_cap       = 32,
  .enroll_dup_overlap = 0.85,
  .enroll_dup_score  = 0.78,
};

const GoodixTouchProfile GOODIX_TOUCH_PROFILE_5F10 = {
  .profile_id        = 0x5f100001u,
  .name              = "goodix5f10",
  .width             = 176,
  .height            = 54,
  .border_margin     = 4,
  .nms_radius        = 6,
  .max_features      = 96,
  .pair_cap          = 48,
  .metric_step       = 2,
  .min_inliers       = 4,
  .min_overlap_ratio = 0.18,
  .accept_threshold  = 0.30,
  .enroll_min_frames = 12,
  .enroll_max_frames = 16,
  .gallery_cap       = 32,
  .enroll_dup_overlap = 0.85,
  .enroll_dup_score  = 0.78,
};

const GoodixTouchProfile GOODIX_TOUCH_PROFILE_GXFP5130 = {
  .profile_id        = 0x51300001u,
  .name              = "gxfp5130",
  .width             = 176,
  .height            = 54,
  .border_margin     = 4,
  .nms_radius        = 6,
  .max_features      = 96,
  .pair_cap          = 48,
  .metric_step       = 2,
  .min_inliers       = 4,
  .min_overlap_ratio = 0.18,
  .accept_threshold  = 0.30,
  .enroll_min_frames = 12,
  .enroll_max_frames = 16,
  .gallery_cap       = 32,
  .enroll_dup_overlap = 0.85,
  .enroll_dup_score  = 0.78,
};

const GoodixTouchProfile GOODIX_TOUCH_PROFILE_533C = {
  .profile_id        = 0x533c0001u,
  .name              = "goodix533c",
  .width             = 108,
  .height            = 88,
  .border_margin     = 4,
  .nms_radius        = 6,
  .max_features      = 96,
  .pair_cap          = 48,
  .metric_step       = 2,
  .min_inliers       = 4,
  .min_overlap_ratio = 0.20,
  .accept_threshold  = 0.30,
  .enroll_min_frames = 12,
  .enroll_max_frames = 16,
  .gallery_cap       = 32,
  .enroll_dup_overlap = 0.85,
  .enroll_dup_score  = 0.78,
};

const GoodixTouchProfile GOODIX_TOUCH_PROFILE_53X5 = {
  .profile_id        = 0x53e50001u,
  .name              = "goodix53x5",
  .width             = 108,
  .height            = 88,
  .border_margin     = 4,
  .nms_radius        = 6,
  .max_features      = 96,
  .pair_cap          = 48,
  .metric_step       = 2,
  .min_inliers       = 4,
  .min_overlap_ratio = 0.20,
  .accept_threshold  = 0.30,
  .enroll_min_frames = 12,
  .enroll_max_frames = 16,
  .gallery_cap       = 32,
  .enroll_dup_overlap = 0.85,
  .enroll_dup_score  = 0.78,
};

const GoodixTouchProfile GOODIX_TOUCH_PROFILE_511 = {
  .profile_id        = 0x05110001u,
  .name              = "goodix511",
  .width             = 64,
  .height            = 80,
  .border_margin     = 3,
  .nms_radius        = 4,
  .max_features      = 80,
  .pair_cap          = 40,
  .metric_step       = 2,
  .min_inliers       = 4,
  .min_overlap_ratio = 0.22,
  .accept_threshold  = 0.30,
  .enroll_min_frames = 12,
  .enroll_max_frames = 20,
  .gallery_cap       = 36,
  .enroll_dup_overlap = 0.85,
  .enroll_dup_score  = 0.78,
};

const GoodixTouchProfile GOODIX_TOUCH_PROFILE_5125 = {
  .profile_id        = 0x51250001u,
  .name              = "goodix5125",
  .width             = 80,
  .height            = 64,
  .border_margin     = 3,
  .nms_radius        = 4,
  .max_features      = 80,
  .pair_cap          = 40,
  .metric_step       = 2,
  .min_inliers       = 4,
  .min_overlap_ratio = 0.22,
  .accept_threshold  = 0.30,
  .enroll_min_frames = 12,
  .enroll_max_frames = 20,
  .gallery_cap       = 36,
  .enroll_dup_overlap = 0.85,
  .enroll_dup_score  = 0.78,
};

const GoodixTouchProfile GOODIX_TOUCH_PROFILE_581A = {
  .profile_id        = 0x581a0001u,
  .name              = "goodix581a",
  .width             = 80,
  .height            = 64,
  .border_margin     = 3,
  .nms_radius        = 4,
  .max_features      = 80,
  .pair_cap          = 40,
  .metric_step       = 2,
  .min_inliers       = 4,
  .min_overlap_ratio = 0.22,
  .accept_threshold  = 0.30,
  .enroll_min_frames = 12,
  .enroll_max_frames = 20,
  .gallery_cap       = 36,
  .enroll_dup_overlap = 0.85,
  .enroll_dup_score  = 0.78,
};

const GoodixTouchProfile GOODIX_TOUCH_PROFILE_53XD = {
  .profile_id        = 0x53ed0001u,
  .name              = "goodix53xd",
  .width             = 64,
  .height            = 80,
  .border_margin     = 3,
  .nms_radius        = 4,
  .max_features      = 80,
  .pair_cap          = 40,
  .metric_step       = 2,
  .min_inliers       = 4,
  .min_overlap_ratio = 0.22,
  .accept_threshold  = 0.30,
  .enroll_min_frames = 12,
  .enroll_max_frames = 20,
  .gallery_cap       = 36,
  .enroll_dup_overlap = 0.85,
  .enroll_dup_score  = 0.78,
};

const GoodixTouchProfile GOODIX_TOUCH_PROFILE_5503 = {
  .profile_id        = 0x55030001u,
  .name              = "goodix5503",
  .width             = 64,
  .height            = 80,
  .border_margin     = 3,
  .nms_radius        = 4,
  .max_features      = 80,
  .pair_cap          = 40,
  .metric_step       = 2,
  .min_inliers       = 4,
  .min_overlap_ratio = 0.22,
  .accept_threshold  = 0.30,
  .enroll_min_frames = 12,
  .enroll_max_frames = 20,
  .gallery_cap       = 36,
  .enroll_dup_overlap = 0.85,
  .enroll_dup_score  = 0.78,
};

const GoodixTouchProfile GOODIX_TOUCH_PROFILE_5E0A = {
  .profile_id        = 0x5e0a0001u,
  .name              = "goodix5e0a",
  .width             = 64,
  .height            = 80,
  .border_margin     = 3,
  .nms_radius        = 4,
  .max_features      = 80,
  .pair_cap          = 40,
  .metric_step       = 2,
  .min_inliers       = 4,
  .min_overlap_ratio = 0.22,
  .accept_threshold  = 0.30,
  .enroll_min_frames = 12,
  .enroll_max_frames = 20,
  .gallery_cap       = 36,
  .enroll_dup_overlap = 0.85,
  .enroll_dup_score  = 0.78,
};

/* Default options selected by Phase 1 ablation on 27c6:55a2 (36 genuine,
 * 2,640 wrong-finger pairs, 192 noise pairs):
 *   32/36 genuine @ 0 FAR (31/36 @ 0.25), 0/2,640 nonzero impostors (max 0.000),
 *   0/192 noise (max 0.000). */
GoodixTouchOptions
goodix_touch_default_options (void)
{
  GoodixTouchOptions opts = {
    .prep_mode          = GOODIX_TOUCH_PREP_ENCLAVE_BLUR,
    .desc_mode          = GOODIX_TOUCH_DESC_BINARY_PAIR,
    .corr_mode          = GOODIX_TOUCH_CORR_RATIO_DEDUP,
    .align_mode         = GOODIX_TOUCH_ALIGN_AFFINE,
    .verify_mode        = GOODIX_TOUCH_VERIFY_DUAL_BITS,
    .min_verify_inliers = 3,
    .refine_shift_1px   = TRUE,
    .ratio_threshold    = 0.90,
    .min_desc_sim       = 0.62,
  };
  return opts;
}

const GoodixTouchProfile *
goodix_touch_profile_by_id (guint32 profile_id)
{
  static const GoodixTouchProfile *const profiles[] = {
    &GOODIX_TOUCH_PROFILE_55A2,
    &GOODIX_TOUCH_PROFILE_55X4,
    &GOODIX_TOUCH_PROFILE_5F10,
    &GOODIX_TOUCH_PROFILE_GXFP5130,
    &GOODIX_TOUCH_PROFILE_533C,
    &GOODIX_TOUCH_PROFILE_53X5,
    &GOODIX_TOUCH_PROFILE_511,
    &GOODIX_TOUCH_PROFILE_5125,
    &GOODIX_TOUCH_PROFILE_581A,
    &GOODIX_TOUCH_PROFILE_53XD,
    &GOODIX_TOUCH_PROFILE_5503,
    &GOODIX_TOUCH_PROFILE_5E0A,
  };

  for (guint i = 0; i < G_N_ELEMENTS (profiles); i++)
    if (profiles[i]->profile_id == profile_id)
      return profiles[i];
  return NULL;
}
