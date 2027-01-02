# Unified Goodix Touch Matcher Design (`goodix-touch`)

Date: 2027-01-02  
Branch: `goodix-tls-unification`  
Baseline checkpoint: annotated tag **`goodix-55a2-stable-2027-01-02`** (`afd2d51`)  
Goal: supersede NBIS (and eliminate `FP_SCAN_TYPE_SWIPE` hacks like `goodix55x4`) with a single geometry-agnostic, OpenCV-free touch matching engine combining the proven pieces of `goodix-enclave` and `goodix-chicago`.

---

## 1. Why a Unified Touch Matcher

NBIS/Bozorth3 expects large (`~250×350+`) full-pad impressions. Goodix host-TLS sensors are much smaller:

| Driver | Sensor Geometry | Current Mode | Current Matcher | Cal Cache Wired |
|---|---|---|---|---|
| `goodix55a2` | `176×54` → `168×48` strip | `PRESS` (enclave) / `SWIPE` (nbis) | `enclave` / `chicago` / `nbis` | Yes (`GX55A2CL`, guard measured) |
| `goodix55x4` | `56×176` → `168×48` rot strip | **`SWIPE`** | **`nbis`** | Yes (`GXTLSCL1`) |
| `goodix5f10` | `176×54` strip | `PRESS` | `sigfm` | Yes (`GXTLSCL1`) |
| `gxfp5130` | `176×54` strip | `PRESS` | `sigfm` / `nbis` | No (no host baseline) |
| `goodix533c` | `108×88` pad | `PRESS` | `sigfm` | No |
| `goodix53x5` | `108×88` pad | `PRESS` | `sigfm` / `nbis` | No (no host baseline) |
| `goodix511` | `88×80` → `64×80` pad | `PRESS` | `nbis` / `sigfm` | Yes (`GXTLSCL1`) |
| `goodix5125` | `80×64` pad | `PRESS` | `chicago` / `sigfm` / `nbis` | Yes (`ImageBase` fix in `6e87f5b`) |
| `goodix581a` | `80×64` pad | `PRESS` | `nbis` / `sigfm` | Yes (`GXTLSCL1`) |
| `goodix53xd` | `64×80` pad | `PRESS` | `sigfm` (required) | No (no host baseline) |
| `goodix5503` | `64×80` pad | `PRESS` | `nbis` / `sigfm` | No (no host baseline) |
| `goodix5e0a` | `64×80` (upscaled `128×160`) | `PRESS` | `nbis` / `sigfm` | No (no host baseline) |

Meanwhile, our two existing custom matchers are complementary halves of the solution:

| Capability | `goodix-enclave` (`55a2` proven) | `goodix-chicago` (`AlgoChicago.dll` RE) | `goodix-touch` (Target) |
|---|---|---|---|
| Geometry-agnostic `(width, height)` | Yes | No (hardcoded `80×64`) | **Yes** (profile-driven) |
| Hardware-validated in this tree | **Yes** (`24/31` offline, `3/3` live normal, `0/6,510` imp ≥ `0.25`) | No (synthetic tests only) | Benchmarked on real `55a2` corpus + synthetic pads |
| External deps (OpenCV, etc.) | None | None | **None** |
| Descriptor | π-invariant 4×4 fine+coarse normalized patch | 48-byte binary descriptor + two-stage popcount Hamming | A/B benchmarked (patch vs binary vs hybrid) |
| Correspondence filter | Mutual-best | Ratio test (`best/second`) + spatial dedup | Mutual-best + ratio/spatial dedup (A/B) |
| Orientation & outlier filter | 9-bin modal recenter + iterative farthest-from-mean | Straight/shifted bit windows | Modal recenter + outlier filter |
| Geometric transform | Signed 2D rigid vector (`θ`, `θ+π`) | 3-point Q8 affine + scale check | Rigid seed + optional bounded affine refinement |
| Dense second-stage verifier | None | Packed `40×32` `primary`/`secondary`/`validity`/`coarse_mask` bit planes | **Half-res packed ridge/phase bit planes + bidirectional overlap** |
| Foreground/ridge mask | Zero-border check (`w >= 120`) | Sobel local-mean mask + consensus partitioning | Shared foreground + ridge-energy mask |
| Enrollment strategy | Fixed 12–16 independent subtemplates | Relation graph + tip/diversity policy + adaptive study | **Relation graph + duplicate rejection + optional bounded study** |
| Code footprint | ~1,080 LOC (`goodix-enclave.c`) | ~620 KB vendored RE tree | Compact clean-room module (`~1,500–2,000 LOC`) |

---

## 2. Proposed Module Layout

Keep `goodix-enclave` untouched at `goodix-55a2-stable-2027-01-02` so we always have a working baseline and clean A/B comparison. Add a new standalone module:

```
libfprint/drivers/goodix-touch/
├── goodix-touch.h          # Public API, profile struct, print/probe types
├── goodix-touch-profile.c  # Per-sensor profiles (55a2, 55x4, 5f10, 511, 5125, 581a, 533c, 53x5, ...)
├── goodix-touch-prep.c     # Preprocessing, ridge enhancement, foreground mask, quality/coverage
├── goodix-touch-feat.c     # Keypoint extraction, adaptive NMS, descriptors, packed bit-plane map
├── goodix-touch-match.c    # Correspondence, rigid/affine alignment, dense verifier, late rejection
├── goodix-touch-tpl.c      # Relation graph enrollment, duplicate guard, optional study, TLV pack/unpack
└── goodix-touch-internal.h # Internal structs & constants
```

Libfprint integration seam:
- Add `FPI_PRINT_GOODIX_TOUCH` guarded by `HAVE_GOODIX_TOUCH` in `fpi-print.{h,c}` and `fpi-image-device.c` (same pattern as `FPI_PRINT_ENCLAVE` and `FPI_PRINT_CHICAGO`).
- Add meson option `-Dgoodix-touch=enabled|disabled` (or per-driver matcher selector supporting `"touch"` alongside `"enclave"`, `"chicago"`, `"sigfm"`, `"nbis"`).
- Wire `goodix_tls_image_cal_cache_{load,save}()` parameters directly into `GoodixTouchProfile` so sensors with calibration share one declarative profile.

---

## 3. Core Pipeline Stages

### 3.1 Per-Sensor Profile (`GoodixTouchProfile`)
All geometry-dependent parameters live in one const struct:
- `profile_id` (u32, stored in template header to prevent cross-sensor mismatch)
- `width`, `height`, `border_margin`
- `nms_radius`, `max_features`, `pair_cap`
- `metric_step` (default `2` → half-res dense verification planes)
- `min_inliers`, `min_overlap_pixels`, `accept_threshold`
- `enroll_min_frames`, `enroll_max_frames`, `gallery_cap` (for optional adaptive study)
- `enroll_dup_overlap` / `enroll_dup_score` (skip near-duplicate center taps)
- `min_empty_mean`, `max_empty_std` (0.0 when unmeasured on hardware)

Example packed half-res metric plane sizes (`metric_step = 2`, 1 bit/pixel):
- `168×48` (`55a2`, `55x4`) → `84×24` = **252 bytes/plane**
- `176×54` (`5f10`, `gxfp5130`) → `88×27` = **297 bytes/plane**
- `108×88` (`533c`, `53x5`) → `54×44` = **297 bytes/plane**
- `80×64` (`5125`, `581a`) → `40×32` = **160 bytes/plane**
- `64×80` (`511`, `53xd`, `5503`, `5e0a`) → `32×40` = **160 bytes/plane**

### 3.2 Stage 1 — Preprocessing, Foreground Mask, and Quality Gate
- Input: flat-fielded or normalized 12-bit/8-bit frame `(width, height)`.
- Local illumination normalization: test `enclave` type-6 separable blur vs `chicago`-style local-mean centering (`11×11` masked mean subtraction + `3×3` `[1 2 1; 2 4 2; 1 2 1]/16` smooth) — critical for heavy/uneven pressure and pre-resting fingers.
- Foreground & ridge mask: exclude saturated pixels (`0`, `4095`), canvas padding, and flat low-gradient background regions.
- Quality + coverage metric (0–100) driving the best-frame resampling loop already proven on `goodix55a2`.

### 3.3 Stage 2 — Keypoints, Descriptors, and Compact Ridge Map
- Gradients via 3×3 Sobel; smoothed structure-tensor orientation via `goodix_enclave_atan2()` (CORDIC Q12, π-periodic).
- 8-neighbour local-maxima collection + adaptive NMS (`profile->nms_radius`, relaxed fallback pass if `< 16` points).
- **Descriptor ablation targets** (benchmark all three on the saved corpus before locking):
  1. `enclave` π-invariant 4×4 fine + coarse normalized patches (`32 B` / keypoint).
  2. `chicago`-style oriented binary gradient/phase descriptor (`24–32 B` / keypoint, popcount Hamming with two-stage early exit).
  3. Hybrid: compact 4×4 fine patch + binary orientation/phase sign bits.
- **Dense half-res verification planes** (no raw pixels stored in templates):
  - `ridge_bits`: 1-bit high-pass ridge/valley polarity at `metric_step` (XOR + popcount ≈ binarized high-pass NCC!)
  - `secondary_bits`: local-quantile intensity bit plane (analog of Chicago `secondary`)
  - `valid_mask`: coarse foreground validity mask (Chicago `coarse_mask` idea)
  - Total per subtemplate for `168×48`: `~600–800 B` of dense maps (much smaller than raw `8 KB` image, invariant to global brightness/contrast shifts).

### 3.4 Stage 3 — Correspondence & Two-Tier Alignment
1. Candidate pairing: mutual-best + A/B test of Chicago ratio test (`best_dist * m1 < second_dist * m2`) and spatial target deduplication (`select_candidates`).
2. Orientation residual recentering (9-bin modal bin) + iterative farthest-from-mean outlier filter (`enclave`).
3. **Rigid seed (`θ` and `θ+π`)** — signed 2D vector consistency (fast, stable even on narrow `168×48` strips where 3-point affine samples are often nearly collinear).
4. **Optional bounded Q8 affine refinement** — initialized from the rigid inliers (least-squares or filtered 3-point check), clamped to mild elastic deformation (`scale ∈ [0.90, 1.12]`, `|shear| ≤ 0.12`). Absorbs heavy-press skin flattening that hurt pre-resting captures on `55a2`.

### 3.5 Stage 4 — Dual-Modality Verification & Late Rejection
On every candidate hypothesis passing `inliers >= min_verify_inliers` (lowered from `4` to `3` *only* when dense verification gates acceptance):
- Compute **bidirectional overlap area** (Chicago `late_rejection_type24` concept) under `transform` and `transform⁻¹` — rejects tiny edge-graze false positives.
- Compute **dense `ridge_bits` agreement** (XOR popcount / overlap count, checking both polarity-aligned orientations `θ` and `θ+π`) and **Chicago-style `config1` agreement/coverage** over `valid_mask`.
- Combine into a normalized `[0.0, 1.0]` score:
  - Hard floor on `overlap_fraction >= min_overlap`
  - Weighted fusion of `keypoint_geom_score` + `dense_ridge_score` + `secondary_agreement`
  - Note from prior `55a2` ablation (`Test C`, high-pass NCC after 2D rigid hypothesis):
    - `min_in=3`: recovered `V1` `7/10`, `V2` `7/8`, `V3` `3/5`, `V4` `5/7` (genuine scores `0.53–0.95`!), **but** raw NCC alone had `allI(896)` max `0.562` (`9` pairs `> 0.25`) — confirming that **keypoint geometry + dense agreement MUST be fused**, never used alone!

### 3.6 Stage 5 — Enrollment Relation Graph & Adaptive Gallery
- Store pairwise `GoodixTouchRelation` transforms (`inliers`, `overlap`, `transform[6]`) between subtemplates as they are enrolled.
- **Duplicate/coverage guard:** during enrollment, if a new press matches an existing subtemplate with high overlap and little new ridge area, either accept as backup up to a small cap or log a coverage hint (like Chicago's `engine_enrollment_policy_accept` tip states).
- **Optional adaptive study** (disabled or gated tightly until multi-finger corpus validates zero drift): admit a verified probe into the gallery up to `gallery_cap` (e.g. `24–32`) only if score is well above accept threshold AND overlap with existing subtemplates is below novelty cap.
  - Prior `55a2` offline evidence (`Test B`, `MAX=60, thr=0.25`): expanding `E2(16)` with `V2+V3` (`29` subtemplates) jumped `V4` recall from **`3/7` → `6/7`** while keeping `maxIMP = 0.202`!

### 3.7 Template Format (`GXTCH01`)
Host-only, explicitly not wire-compatible with Windows templates:
- 8-byte magic `"GXTCH01\0"`
- u32 `version`, u32 `profile_id`, u16 `width`, u16 `height`, u16 `sub_count`, u16 `flags`
- Subtemplate array:
  - quality/coverage scalars + keypoint records + compact descriptors
  - packed half-res `ridge_bits`, `secondary_bits`, `valid_mask`
- Optional relation table (`(i, j, inliers, transform[6])`)
- Trailing IEEE CRC-32 (`0xEDB88320`)

---

## 4. Validation & Rollout Plan

1. **Phase 1 — Standalone Offline Prototype & Ablation Harness** (no driver changes yet):
   - Compile `goodix-touch` against the saved `55a2` scratch corpus (`touch_dumps`, `touch2_dumps`, `pretouch_dumps`, `rigid_dumps`, `f96_dumps`, `verify_dumps`, wrong fingers, noise) AND synthetic rotated/translated/stretched/cropped `80×64`, `64×80`, `108×88` frames.
   - Benchmark every knob vs `goodix-enclave` baseline (`24/31` genuine, `0/6,510` impostor ≥ `0.25`, `0/1,400` noise):
     - Enclave blur vs Chicago local-mean centering
     - Patch descriptor vs binary Hamming vs hybrid
     - Mutual-best vs Chicago ratio test + spatial dedup
     - Rigid vs rigid + bounded affine
     - Dense `ridge_bits` XOR/popcount + `config1` + bidirectional overlap fusion
     - Relation-graph dedup & adaptive study simulation (strictly checking wrong-finger drift!)
2. **Phase 2 — Wire `FPI_PRINT_GOODIX_TOUCH` & Validate on Live `27c6:55a2`:**
   - Keep `enclave` selectable via `-Dgoodix55a2-matcher=enclave` as fallback.
   - Run live enroll + verify matrix (normal, light, heavy/pre-resting, angled, edge, multiple wrong fingers).
   - Measure latency/CPU per verify and template size.
3. **Phase 3 — First Migration off `SWIPE`/NBIS: `goodix55x4` (`168×48` rotated strip):**
   - Switch `goodix55x4` from `FP_SCAN_TYPE_SWIPE`/NBIS to `FP_SCAN_TYPE_PRESS` + `goodix-touch` (gated behind matcher option until hardware-tested by a `55x4` owner).
4. **Phase 4 — Extend to `5f10`, `gxfp5130`, and Square Pads (`511`, `5125`, `581a`, `5503`, `53xd`, `5e0a`, `533c`, `53x5`):**
   - Fill measured `min_empty_mean`/`max_empty_std` and pad-specific thresholds as real hardware captures are contributed.

---

## 5. Open Decisions (Align Before Implementation)

1. **Module name & coexistence:** add new `libfprint/drivers/goodix-touch/` (`FPI_PRINT_GOODIX_TOUCH`) alongside `goodix-enclave` and `goodix-chicago` (keeps `goodix-55a2-stable-2027-01-02` untouched and benchmarkable).
2. **First ablation scope:** start with Phase 1 standalone harness on our real `55a2` corpus (no changes to installed `/usr/lib64/libfprint-2.so.2.0.0` until Phase 1 beats `24/31` genuine with `0` wrong-finger false accepts!).
3. **Adaptive gallery:** keep template-study/auto-learning **off by default** in Phase 2 until tested against a larger multi-finger corpus (to guard against impostor poisoning), while shipping **enrollment relation-graph dedup** enabled from day 1.
4. **Migration priority after `55a2`:** target `goodix55x4` (`SWIPE`/NBIS → `PRESS`/`goodix-touch`) first, then `5f10`/`511`/`581a`/`5125`.

---

## 6. Phase 1 Implementation & Ablation Results (2027-01-02)

Standalone clean-room module implemented at `libfprint/drivers/goodix-touch/` (zero OpenCV, `-Wall -Wextra -Werror` clean, pure C + GLib + `-lm`):
- `goodix-touch.h`, `goodix-touch-internal.h`
- `goodix-touch-profile.c` (12 built-in sensor profiles: `55a2`, `55x4`, `5f10`, `gxfp5130`, `533c`, `53x5`, `511`, `5125`, `581a`, `53xd`, `5503`, `5e0a`)
- `goodix-touch-prep.c` (CORDIC Q12 `atan2`, type-6 blur, optional Chicago-style masked `11×11` local-mean centering, foreground/saturation mask, high-pass plane)
- `goodix-touch-feat.c` (Sobel, adaptive NMS, 4×4 π-invariant patches, π-invariant 128-bit binary pair descriptor, half-res packed `ridge_bits` / `secondary_bits` / `valid_bits`)
- `goodix-touch-match.c` (mutual-best / Lowe ratio + spatial dedup, 9-bin modal recenter, iterative outlier filter, rigid `θ`/`θ+π` seed + bounded affine least-squares refinement, dense bit-plane verifier with 1 px micro-shift, balanced Dice excess-over-chance secondary score, bidirectional overlap late rejection)
- `goodix-touch-tpl.c` (pairwise relation graph, duplicate detection, optional bounded adaptive study, `GXTCH01` TLV pack/unpack with `profile_id` + IEEE CRC-32)

### Real `27c6:55a2` Corpus (36 genuine across 5 sessions, 2,640 wrong-finger pairs, 192 noise pairs)

Final Round 3 (with balanced Dice secondary metric + dense late rejection):

| Config | GAR @ 0-FAR | V1 | V2 | V3 | V4 | V5 | Wrong-finger (`2,640` pairs) | Noise | `minG` |
|---|---:|---:|---:|---:|---:|---:|---|---:|---:|
| `0. enclave_base` (`PATCH_4X4` + `MUTUAL` + `RIGID` + `GEOM`) | `29/36` | `7/10` | `8/8` | `5/5` | `5/7` | `4/6` | `7/2,640` nonzero (`lI=0.198 sI=0.202`) | `0.000` | `0.203` |
| **`A. blur + BIN + RATIO(0.90) + AFF + DUAL(3)` *(default)*** | **`32/36`** | **`8/10`** | **`8/8`** | **`5/5`** | **`7/7`** | **`4/6`** | **`0/2,640` nonzero (`max 0.000`)** | **`0.000`** | **`0.249`** |
| `B. blur + BIN + RATIO(0.90) + AFF + DUAL(4)` | `30/36` | `7/10` | `8/8` | `5/5` | `6/7` | `4/6` | `0/2,640` nonzero (`max 0.000`) | `0.000` | `0.249` |
| `C. blur + BIN + RATIO(0.93) + AFF + DUAL(3)` | `31/36` | `7/10` | `8/8` | `5/5` | `7/7` | `4/6` | `0/2,640` nonzero (`max 0.000`) | `0.000` | `0.320` |
| `D. LCTR + BIN + RATIO(0.90) + AFF + DUAL(3)` | `27/36` | `8/10` | `5/8` | `5/5` | `5/7` | `4/6` | `1/2,640` nonzero (`sI=0.263`) | `0.000` | `0.286` |
| `F. cap64 + blur + BIN + RATIO(0.90) + AFF + DUAL(3)` | `32/36` | `8/10` | `8/8` | `5/5` | `7/7` | `4/6` | `0/2,640` nonzero (`max 0.000`) | `0.000` | `0.249` |

- **Adaptive study simulation (`F`, `E2 → +V2 → +V3 → test V4`):** `28` subtemplates (`+12` studied) → **`V4 = 7/7 @ 0.25`** with **`maxIMP = 0.000`**.
- **Template size (`E2`, 16 subtemplates + relations):** `~86 KB` packed `GXTCH01`; **~9.3 ms/verify** on host CPU.
- **Why `secondary_bits` switched from raw accuracy to Dice excess-over-chance:** in Round 2, sparse 80th-percentile zero-agreement inflated `sec` to `0.667` on an impostor (`ridge = 0.217`). Switching to chance-corrected Dice collapsed all `2,640` wrong-finger pairs to **`0.000`**.
- **Why `LCTR` stays optional (off by default):** on flat-fielded `55a2` frames it reduced `V2` from `8/8 → 5/8`; it remains selectable via `GOODIX_TOUCH_PREP_LOCAL_CENTER` for uncalibrated sensors.

### Synthetic Pad Geometry & `GXTCH01` Serialization Verification (Default Options)

All profiles passed duplicate-rejection, `GXTCH01` pack/unpack round-trip, 1-bit CRC corruption rejection, and wrong-`profile_id` rejection assertions:

| Profile | Size | Feats | Shift | Rot 14° | Flip 180° | Stretch 5% | Synthetic Impostor |
|---|---|---:|---:|---:|---:|---:|---:|
| `goodix55a2` | `168×48` | `76` | `0.743` | `0.768` | `0.782` | `0.509` | `0.000` |
| `goodix55x4` | `168×48` | `76` | `0.743` | `0.768` | `0.782` | `0.509` | `0.000` |
| `goodix5f10` | `176×54` | `94` | `0.758` | `0.759` | `0.805` | `0.479` | `0.256`* |
| `goodix533c` | `108×88` | `95` | `0.784` | `0.826` | `0.792` | `0.473` | `0.000` |
| `goodix5125` | `80×64` | `80` | `0.757` | `0.851` | `0.833` | `0.808` | `0.000` |
| `goodix511` | `64×80` | `80` | `0.738` | `0.790` | `0.796` | `0.810` | `0.000` |

*\*Identical-frequency synthetic sine-wave aliasing (`g=0.20, r=0.35, s=0.14`); motivates keeping `accept_threshold = 0.30` on unmeasured sensors until real hardware captures arrive.*

### Next Step (Phase 2)
Wire `FPI_PRINT_GOODIX_TOUCH` (`HAVE_GOODIX_TOUCH`) into `meson.build`, `fpi-print.{h,c}`, `fpi-image-device.c`, `goodix55a2.c` (`-Dgoodix55a2-matcher=touch`), and `goodix55x4.c` (`FP_SCAN_TYPE_PRESS` behind `-Dgoodix55x4-matcher=touch`), leaving `goodix-enclave` intact for fallback and live A/B testing on `27c6:55a2`.

---

## 7. Phase 2 Integration & Verification (2027-01-02)

Wired `FPI_PRINT_GOODIX_TOUCH` (`HAVE_GOODIX_TOUCH`) cleanly alongside `FPI_PRINT_ENCLAVE` and `FPI_PRINT_CHICAGO`:
- **Build options (`meson_options.txt`, `meson.build`, `libfprint/meson.build`):**
  - Added `"touch"` choice to `-Dgoodix55a2-matcher` (`GOODIX55A2_USE_TOUCH`).
  - Added `-Dgoodix55x4-matcher` (`"nbis"` default, `"touch"` → `GOODIX55X4_USE_TOUCH`).
  - Compiled `libfprint/drivers/goodix-touch/*.c` unconditionally (zero extra deps).
- **Core print/image hooks (`fpi-image.h`, `fp-image.c`, `fpi-print.{h,c}`, `fp-print.c`, `fpi-image-device.c`):**
  - Stores packed 1-subtemplate `GXTCH01` `GBytes *` on `FpImage.touch_probe`.
  - Simplified `fpi_print_set_type()` free-function selection (no combinatorial `#if/#elif`).
  - Added `goodix_touch_profile_by_id()` and `goodix_touch_template_match_tpl()` so `fpi_print_touch_match()` automatically resolves each sensor's profile (`accept_threshold`, `min_overlap_ratio`, `nms_radius`, etc.) from the serialized header.
  - Added `fp_print_equal()`, `fp_print_serialize()`, and `fp_print_deserialize()` cases for `FPI_PRINT_GOODIX_TOUCH`.
- **Drivers:**
  - `goodix55a2.c`: `GOODIX55A2_USE_TOUCH` switches to `FP_SCAN_TYPE_PRESS`, `168×48`, `16` enroll stages, best-frame touch sampling, and `FPI_PRINT_GOODIX_TOUCH` (keeping `HAVE_GOODIX_ENCLAVE` intact).
  - `goodix55x4.c`: `GOODIX55X4_USE_TOUCH` switches the `SWIPE`/NBIS holdout to `FP_SCAN_TYPE_PRESS`, fixed `168×48`, `16` enroll stages, best-frame rotated touch sampling, and `FPI_PRINT_GOODIX_TOUCH` (with `#ifndef GOODIX55X4_USE_TOUCH` guarding `submit_swipe()` so zero unused-function warnings remain).
- **Unit test (`tests/test-goodix-touch.c`, `tests/meson.build`):**
  - Registered `unit-tests - libfprint:goodix-touch`: tests `goodix_touch_profile_by_id()`, duplicate rejection, `GXTCH01` round-trip, 1-bit CRC corruption rejection, wrong `profile_id` rejection, flat-frame handling, and synthetic shift/rot14°/flip180°/stretch5%/impostor checks across `55a2`, `55x4`, `5f10`, `533c`, `5125`, and `511`.

### Verification
- `build-touch-test` (`-Ddrivers=goodix55a2,goodix55x4 -Dgoodix55a2-matcher=touch -Dgoodix55x4-matcher=touch`): **`13/13` passed, `0` failed, `21` skipped**.
- `build-enclave-install` (`-Ddrivers=goodix55a2,goodix55x4 -Dgoodix55a2-matcher=enclave`): **`13/13` passed, `0` failed, `21` skipped** (zero regressions).
- **Installed `/usr/lib64/libfprint-2.so.2.0.0`:** left on the verified `enclave` build (`goodix-55a2-stable-2027-01-02`) until live-testing `touch` (switching to `touch` requires re-enrolling since enrolled print `7` is `FPI_PRINT_ENCLAVE`).

### Live Test Command (When Ready)
```bash
sudo ninja -C build-touch-test install && sudo ldconfig && sudo systemctl restart fprintd
# then re-enroll (old enclave print 7 is FPI_PRINT_ENCLAVE) and run fprintd-verify
```
*(Rollback anytime: `sudo ninja -C build-enclave-install install && sudo ldconfig && sudo systemctl restart fprintd`.)*

---

## 8. Phase 3/4 Cross-Driver Rollout (`-Dgoodix-touch-drivers=...`)

Extended the unified `goodix-touch` matcher to **all 11 `FpImageDevice` Goodix TLS drivers** using a single declarative build option and a shared header helper:

- **Build option (`meson_options.txt`, `meson.build`):**
  - Added `-Dgoodix-touch-drivers` array option (e.g. `goodix5f10,goodix511,goodix581a` or `all`).
  - Explicit `-Dgoodix55a2-matcher` / `-Dgoodix55x4-matcher` values take precedence over `goodix-touch-drivers=all`.
- **Shared driver helper (`libfprint/drivers/goodix-touch/goodix-touch-driver.h`):**
  - `goodix_touch_attach_probe_u16()` (direct 12-bit extraction for `53x5`, `gxfp5130`)
  - `goodix_touch_attach_probe_u8()` (8-bit extraction for `5f10`, `511`, `5125`, `581a`, `5503`, `53xd`)
  - `goodix_touch_attach_probe_u8_half()` (`2×2` downsample helper for upscaled `5e0a` `128×160 → 64×80`)
- **Drivers wired in Phase 3/4:**

| Driver | Native Size | Macro | Input Path | Notes |
|---|---|---|---|---|
| `goodix5f10` | `176×54` | `GOODIX5F10_USE_TOUCH` | `img->data` (u8) | Already `PRESS`; replaces `sigfm`/`nbis` |
| `goodix511` | `64×80` | `GOODIX511_USE_TOUCH` | `img->data` (u8) | Both burst & single capture sites wired |
| `goodix5125` | `80×64` | `GOODIX5125_USE_TOUCH` | `img->data` (u8) | Takes precedence over `chicago`/`sigfm` when opted in |
| `goodix581a` | `80×64` | `GOODIX581A_USE_TOUCH` | `img->data` (u8) | Replaces `sigfm`/`nbis` |
| `goodix5503` | `64×80` | `GOODIX5503_USE_TOUCH` | `img->data` (u8) | Replaces `sigfm`/`nbis` |
| `goodix53xd` | `64×80` | `GOODIX53XD_USE_TOUCH` | `img->data` (u8) | Relaxed `538d` `#ifndef HAVE_SIGFM` gate + guarded `goodix53xd_match.c` SIGFM funcs so it builds OpenCV-free |
| `goodix5e0a` | `64×80` | `GOODIX5E0A_USE_TOUCH` | `2×2` downsample if `128×160` | Handles both native and upscaled frames |
| `goodix53x5` | `108×88` | `GOODIX53X5_USE_TOUCH` | raw 12-bit `pixels` | Skips 2× NBIS bilinear upscale hack |
| `gxfp5130` | `176×54` | `GXFP5130_USE_TOUCH` | raw 12-bit `img->pixels` | Replaces `sigfm`/`nbis` |

*(Note: `goodix533c` is a standalone custom `FpDevice` driver rather than `FpImageDevice`, so it stays on its own `sigfm` path for now — `GOODIX_TOUCH_PROFILE_533C` is already ready when it migrates to `FpImageDevice`.)*

### Verification
- `build-all-touch` (all 11 `FpImageDevice` Goodix TLS drivers, `-Dgoodix-touch-drivers=all`, **OpenCV-free**): **`20/20` passed, `0` failed, `21` skipped**.
- Note: only `27c6:55a2` is validated on real hardware in this tree; all other profiles keep conservative `accept_threshold = 0.30` and `min_empty_mean/max_empty_std = 0.0` until real captures are contributed.

---

## 9. Race, Memory-Safety & UB Audit Fixes (2027-01-02)

Static audit across `goodix-touch/*.c`, core hooks, and all 11 driver integrations (note: `libasan`/`libubsan`/`valgrind` are not installed on this host, so dynamic sanitizer runs were unavailable):

### Confirmed & Fixed Issues
1. **Heap OOB read on crafted/corrupt `GXTCH01` (`goodix-touch-tpl.c`):**
   - `goodix_touch_template_unpack()` previously trusted `map.step`, `map.mw`, `map.mh`, and `map.nbytes` independently. Now rejects unknown `profile_id` (when `expected_profile == NULL`), enforces `w, h ∈ [8, 1024]`, `step ∈ [1, 8]`, exact `mw/mh/nbytes` consistency, `valid_count <= mw * mh`, `rel_n <= sub_n * sub_n`, valid relation endpoints (`a, b < sub_n`), `isfinite()` on all serialized doubles, and overflow-safe `body_end - pos < need` bounds checks.
2. **Synchronous `deactivating` / SSM teardown races:**
   - `goodix55x4.c`: guarded `emit_touch_best()` and `retry_scan()` with `!self->deactivating`, and in `SCAN_PROCESS` guarded `fpi_ssm_jump_to_state(ssm, SCAN_FDT_UP)` with `self->deactivating || self->scan_ssm != ssm` (since `fpi_image_device_image_captured()` can synchronously trigger deactivation).
   - `goodix55a2.c`: guarded `emit_touch_best()` and its pack-failure `retry_scan()` with `self->deactivating`.
   - `goodix5e0a.c`: guarded retry path with `self->deactivating` (calling `fpi_ssm_mark_completed`) and guarded `fpi_ssm_jump_to_state(ssm, SCAN_GET_IMAGE)` with `self->scan_ssm == ssm`.
   - `goodix5f10.c`, `goodix511.c`, `goodix581a.c`, `goodix5503.c`, `goodix53xd.c`, `goodix53x5.c`: guarded `retry_scan()` with `!self->deactivating` and added `NULL` `img` guards (`g_clear_object`) before reading `img->data`.
3. **`NaN` / `lrint` UB / buffer-bound hardening (`goodix-touch-match.c`, `goodix-touch-feat.c`):**
   - `solve_3x3()` checks `isfinite()` on solutions; `affine_is_sane()` checks `isfinite()` and negated range comparisons (`!(x >= lo && x <= hi)`) so `NaN` cannot slip past.
   - `verify_dense_map()` checks `isfinite()` and bounds before `lrint()`.
   - `goodix_touch_match_probes()` validates non-NULL metric planes and `step > 0` before `DUAL_BITS` verification.
   - `goodix_touch_extract_probe{,_u8}()` enforce `width, height ∈ [8, 1024]`.
4. **Regression tests (`tests/test-goodix-touch.c`):**
   - Added `/goodix-touch/malformed-gxtch01` testing unknown `profile_id`, out-of-bounds dimensions, `step=0`/`step=99`, `mw/mh` mismatch, `valid_count > mw*mh`, `rel_n > sub_n*sub_n`, and oversized `extract_probe()`.

### Re-Verification
- `build-all-touch`: **`20/20` passed, `0` failed, `21` skipped**.
- `build-touch-test`: **`13/13` passed, `0` failed, `21` skipped**.
- `build-enclave-install`: **`13/13` passed, `0` failed, `21` skipped**.
