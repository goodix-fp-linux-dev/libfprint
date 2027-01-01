/* SPDX-License-Identifier: LGPL-2.1-or-later */
/*
 * Goodix 55a2-family enclave matcher — clean-room reimplementation of the
 * DECODED pipeline only (AdapterEnclave.signed.dll, 3.1.581.517).
 * UNVALIDATED: no SGX oracle exists; every constant/behaviour below comes
 * from static Ghidra decompilation and has not been checked against a
 * device. Do not treat scores/thresholds as vendor-verified.
 *
 * Copyright (C) 2026 Elvin Starry
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

/* UNVALIDATED: feature record, 0x38 bytes (FUN_180029860/FUN_180027920). */
typedef struct {
  guint32 x;            /* +0x00, (x+8) & 0xfff0 */
  guint32 y;            /* +0x04, (y+8) & 0xfff0 */
  guint16 orientation;   /* +0x08, (orientation + 0x80) & 0xff00 */
  guint16 quality;       /* +0x0a */
  guint32 field_0c;      /* +0x0c */
  guint32 field_10;      /* +0x10 */
  guint32 field_14;      /* +0x14 */
  guint32 field_18;      /* +0x18 */
  guint32 field_1c;      /* +0x1c */
  guint32 field_20;      /* +0x20 */
  guint32 field_24;      /* +0x24 */
  guint32 field_28;      /* +0x28 */
  guint32 field_2c;      /* +0x2c */
  guint32 field_30;      /* +0x30 */
  guint32 field_34;      /* +0x34 */
} GoodixEnclaveFeature;

typedef struct _GoodixEnclaveTemplate GoodixEnclaveTemplate; /* opaque */

#define GOODIX_ENCLAVE_MAX_FEATURES 60u
#define GOODIX_ENCLAVE_ENROLL_MIN_FRAMES 12u
#define GOODIX_ENCLAVE_ENROLL_MAX_FRAMES 16u
/* UNVALIDATED accept threshold (0..1 scale); documented, not vendor-true. */
#define GOODIX_ENCLAVE_ACCEPT_THRESHOLD 0.5

/* Separable 1D blur, horizontal then vertical, uint16 fixed point.
 * type 6: [21845,21845,21845] sum 65535; type 7: 5-tap sum 65536. */
void goodix_enclave_blur (const guint16 *src, guint16 *dst,
                          guint width, guint height, guint type);
/* Sobel Gx/Gy planes plus cross (2*Gx*Gy) and anisotropy (Gx*Gx-Gy*Gy). */
void goodix_enclave_sobel (const guint8 *src, guint width, guint height,
                           gint32 *gx, gint32 *gy, gint32 *cross, gint32 *aniso);
/* CORDIC atan2 (FUN_18004cdb0); result biased by -0x3244, scale 0x6488. */
gint32 goodix_enclave_atan2 (gint32 y, gint32 x);
/* Quality core (FUN_1800270c0): 0..100 score + coverage percent. */
gint goodix_enclave_quality (const guint8 *img, guint width, guint height,
                             guint mode, gint *coverage_out);
/* Feature extraction from a 12-bit frame; records sorted by quality desc. */
gboolean goodix_enclave_extract_features (const guint16 *raw,
                                          guint width, guint height,
                                          GoodixEnclaveFeature *out,
                                          guint *count_out, GError **error);
/* Enroll 12-16 raw frames into a subtemplate set; verify one raw frame. */
gboolean goodix_enclave_enroll (const guint16 *frames, guint frame_count,
                               guint width, guint height,
                               GoodixEnclaveTemplate **out, GError **error);
void goodix_enclave_template_free (GoodixEnclaveTemplate *tpl);
gdouble goodix_enclave_verify (const GoodixEnclaveTemplate *tpl,
                               const guint16 *raw, guint width, guint height);
/* TLV pack/unpack round-trip only. */
GBytes *goodix_enclave_template_pack (const GoodixEnclaveTemplate *tpl,
                                      GError **error);
guint goodix_enclave_template_count (const GoodixEnclaveTemplate *tpl);
guint goodix_enclave_template_sub_count (const GoodixEnclaveTemplate *tpl, guint idx);
GoodixEnclaveTemplate *goodix_enclave_template_unpack (GBytes *bytes,
                                                       GError **error);

/* Single-frame probe (verify path) or packed enrolled template (enroll path). */
struct _GoodixEnclaveProbe {
  guint count;
  GoodixEnclaveFeature feats[GOODIX_ENCLAVE_MAX_FEATURES];
  guint8 *packed_template; /* set on enroll path only */
  gsize packed_len;
};
typedef struct _GoodixEnclaveProbe GoodixEnclaveProbe;

/* Build a one-subtemplate template from extracted probe features. */
GoodixEnclaveTemplate *goodix_enclave_template_from_features (
  const GoodixEnclaveFeature *feats, guint count);
GoodixEnclaveProbe *goodix_enclave_probe_new (void);
void goodix_enclave_probe_free (GoodixEnclaveProbe *probe);
/* Score a feature set against an unpacked template; 0..1. UNVALIDATED. */
const GoodixEnclaveFeature *goodix_enclave_template_features (const GoodixEnclaveTemplate *tpl, guint *count_out);
gdouble goodix_enclave_match_features (const GoodixEnclaveTemplate *tpl,
                                       const GoodixEnclaveFeature *feats,
                                       guint count);

G_END_DECLS
