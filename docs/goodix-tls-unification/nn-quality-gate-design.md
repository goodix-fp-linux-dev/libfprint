# 55a2 stripe quality-gate (NN side-track) — design

**Status:** DESIGN + SPIKE ONLY. No driver code, no meson changes, no
hardware validation. Nothing in this document is enabled by default.
**Branch:** `lane-nn` (base `15a13a9`). **Date:** 2026-12-31.
**Spike:** [`nn-spike/spike.py`](nn-spike/spike.py) (throwaway, synthetic-only).
**Predecessor context:** the captcha-NN side-track noted in the handoff
roadmap (`10-OPEN-DECISIONS-ROADMAP.md`, not present in this tree — see §7
note); the amazecc-api reference is summarised in §6 from a live fetch.

---

## 1. What it gates — and what it must never do

The 55a2 driver already has two scalar gates on the stripe pipeline:

| Gate | Site | Rule today |
|---|---|---|
| Finger presence (on) | `goodix55a2.c:1561` `SCAN_PROCESS` | `mean >= 18.0 && active_fraction >= 0.20`, 2 consecutive frames (`GOODIX55A2_FINGER_ON_*`) |
| Finger presence (off) | `goodix55a2.c:1577` / `1615` | `mean <= 10.0 || active_fraction <= 0.12`, 3 consecutive frames |
| Stripe keep/drop | `append_swipe_frame()` `goodix55a2.c:1431` | keep iff `MAD vs last kept stripe >= GOODIX55A2_STRIPE_KEEP_MAD (22)`, after `goodix55a2_normalize` + `crop_stripe` + `stripe_contrast` (5/95 stretch) |

The proposed quality-gate is a *third, optional* decision at exactly these
two points: given scalar features already computed for the frame, output
`keep` / `drop` (stripe) or `present` / `absent` (finger). It is a
**bad-frame rejector / presence refiner**, not a new image algorithm.

### Must NEVER do

- **No matching.** It must not touch `bz3_threshold` (currently 26,
  `goodix55a2.c:2001`), NBIS/bozorth3 scores, template creation, or
  enrol/verify decisions. It never sees another finger's data.
- **No threshold/MAD changes.** `GOODIX55A2_STRIPE_KEEP_MAD` (22),
  `FINGER_ON/OFF_MEAN` (18/10), `FINGER_ON/OFF_FRACTION` (0.20/0.12) and
  the frame counts (2/3) stay exactly as they are. The gate may only
  *add* a veto in front of them (see §5), never retune them. Any future
  change to those constants needs hardware validation per the repo rules.
- **No new sensor data.** No raw-frame storage, no new USB traffic, no
  per-pixel model input (see §2). No biometric capture may be committed
  or used for training (§4).
- **No default-on behaviour.** Flag OFF by default; with the flag off,
  the driver is byte-for-byte the current behaviour (see §5).

## 2. Input features (already computed, or one cheap pass)

All features are derived from values the pipeline already produces —
`goodix_tls_image_finger_metrics()` (`mean`, `active_fraction`, threshold
24) on the flat-field-corrected 12-bit frame, and
`goodix_tls_image_mean_abs_diff()` (MAD) on the contrast-stretched
168×48 stripe. No new sensor data, no new I/O.

| # | Feature | Source | Presence? | Keep/drop? |
|---|---|---|---|---|
| 1 | `mean` | `finger_metrics` | yes | no |
| 2 | `active_fraction` | `finger_metrics` (threshold 24) | yes | no |
| 3 | `p95_minus_p5` | 5/95 percentiles already taken by `contrast_stretch` histogram | yes | yes |
| 4 | `stddev` | one pass over the stripe (or reuse histogram) | yes | yes |
| 5 | `hf_energy` | mean \|Δx\| over adjacent stripe pixels | yes | yes |
| 6 | `mad_vs_prev` | `stripe_mad` vs last kept stripe (integer MAD, already computed) | **no** (no previous stripe) | yes |

Feature vector, pinned order, version `NN_GATE_FEATURES_V1`:

- **Presence (5):** `mean, active_fraction, p95_minus_p5, stddev, hf_energy`.
- **Keep (6):** same 5 plus `mad_vs_prev` appended. Presence must not
  depend on `mad_vs_prev` (it is undefined before the first kept stripe).

Cost: features 3–5 are a single O(168×48) pass over a buffer that is
already in memory; no allocation. The spike's `features()` in
`nn-spike/spike.py` is the reference definition.

## 3. Model class decision

**Decision: logistic regression (or a depth-2/3 decision tree) on the
5–6 scalar features. Not a 1-layer NN on pixels.**

Justification:

1. **The amazecc precedent is the wrong shape for this job.** Its
   `solveCaptcha.ts` feeds *binarised character bitmaps* (fixed
   24×28-ish blocks, 6 blocks of 32 chars) into a single dense layer
   (`logits = biases + flat · weights`, `bitmaps.ts` holds the
   weight/bias tables). That works there because the input is a
   *fixed-shape, cropped, binarised* character. A 55a2 stripe is
   168×48 = 8 064 pixels of unlabelled periodic ridges with no fixed
   crop and no per-pixel ground truth — a pixel-input NN would need
   labelled finger-present frames, which this lane must not use (§4).
2. **Features already carry the signal.** The existing scalar gates
   (`mean`/`active_fraction`, MAD) already separate most cases; a
   linear score over 5–6 well-chosen statistics can only add
   *interactions* (e.g. high mean but low `hf_energy` = glare/flat
   artefact, not ridges). Logistic regression captures exactly that
   with 7 parameters; a depth-3 tree captures it with axis-aligned
   splits and is even easier to audit.
3. **Auditability > expressiveness.** A 7-parameter linear model can
   be reviewed, dumped, and explained in one table; a 1-layer NN over
   pixels (8 064 inputs) cannot, and would need a feature extractor
   to be useful anyway — at which point it is this model with extra
   steps.
4. **Spike evidence (§6):** the logistic gate matches or beats the
   best single-feature stump on held-out synthetic data, and beats the
   current scalar baselines by 5–33 points. If a tree is wanted for
   the C table, it should be fitted to the same features and pinned
   the same way; the spike ships the logistic form because its weights
   export directly as the §5 static table.

## 4. Training data plan (finger-free / synthetic only)

**Hard rule: no finger-present captures, ever.** `~/goodix55a2-corpus/`
is mode-700 private biometric data and is out of scope for this lane
(and for any lane). Training uses only:

1. **Empty-sensor frames** — finger-off captures of the sensor itself
   (baseline/noise). These are the legitimate "absent" class and are
   already what calibration uses (`GOODIX55A2_CALIBRATION_FRAMES`).
2. **Synthetic stripes** — generated from the existing test fixtures
   and from the generator in `nn-spike/spike.py`: quasi-periodic
   ridge patterns (period 7–11 px, phase wobble across rows, partial
   coverage) plus Gaussian noise, and flat backgrounds with gradients.
   This is the spike's entire training set; it is labelled by
   construction, never by a real finger.
3. **Community empty-frame corpora** — only frames with an explicit
   finger-free provenance (e.g. umockdev / empty-sensor dumps in the
   public forks listed in `research/02-dumps-and-device-matrix.md`),
   re-verified finger-free before use. If provenance is ambiguous,
   treat as finger-present and exclude.

Synthetic positives are *labelled by construction* (ridge pattern
injected) — this is what makes the gate trainable without any
biometric data. The known risk is the synthetic↔real gap; §8 lists
the hardware validation required before anything ships, and the gate
must stay behind the OFF-by-default flag until then.

## 5. Offline C inference + compile-time flag

- **Model as a static table.** One `static const` header (shape
  demonstrated by `nn-spike/model_export.h`: `mu`, `sd`, `w`, `bias`
  arrays, `gdouble`), generated offline by the Python spike — never
  computed at runtime. Inference is standardise + dot product + sign:
  ≤ 6 multiply-adds, no allocation, no heap, glib only.
- **Compile-time flag, default OFF.** Suggested: a meson option
  `goodix55a2-nn-gate` (boolean, default `false`) that defines
  `GOODIX55A2_NN_GATE` for the driver build; the driver then calls
  `goodix55a2_nn_gate_present()` / `_keep()` *in addition to* the
  existing scalar rules, and a veto (`gate says absent/drop`) wins.
  With the option off, no code path changes — the existing thresholds
  and MAD rule run untouched. (Meson/driver files are **not** changed
  by this lane; this is the integration sketch for the parent.)
- **No runtime dependency** beyond glib; the table lives in the driver
  translation unit, not a data file, so there is no load path to
  secure or fail on.

## 6. Spike results (synthetic only)

`nn-spike/spike.py`, seed 22194, numpy 2.5.5, 4 000 samples/class
(2 000 presence + 2 000 keep pairs), 70/30 train/test split,
deterministic. Reproduce: `python3 nn-spike/spike.py --samples 4000`.

| Task | Model | Held-out accuracy |
|---|---|---|
| Presence (ridge vs flat) | logistic, 5 feats | **0.9700** (TP 580 / TN 584 / FP 9 / FN 27, n=1200) |
| Presence baseline | `mean >= 18` (current `FINGER_ON_MEAN`) | 0.6408 |
| Presence best stump (train) | `stddev >= 14.2` | 0.9746 (train only) |
| Keep/drop (new vs duplicate) | logistic, 6 feats | **0.9817** (TP 263 / TN 326 / FP 0 / FN 11, n=600) |
| Keep baseline | `MAD >= 22` (current `STRIPE_KEEP_MAD`) | 0.9283 |

Honest caveats:

- Presence's best single stump (`stddev`) nearly matches the logistic
  model on synthetic data — the logistic win is small there, and the
  keep-task win over the MAD rule is the more meaningful signal.
- The spike's presence fit carried a constant `mad_vs_prev` column
  (always 0, sd forced to 1, fitted weight 0); the shipped presence
  table must use the 5-feature vector of §2, not this 6-column export.
- These numbers measure *synthetic separability only*. They say the
  feature set can separate the generator's classes; they say nothing
  about real fingers. Hardware validation (§8) is the only evidence
  that counts.

## 7. amazecc-api reference (fetched live, 2026-12-31)

Reachable via `raw.githubusercontent.com`. `src/app/api/login/
solveCaptcha.ts` + `bitmaps.ts` do: decode (jpeg-js/pngjs or sharp) →
saturation channel → fixed 40×200 grid → 6 fixed character blocks →
per-block mean-binarisation → one dense layer (`logits = biases +
flat · weights`, softmax over `ABCDEFGHJKLMNPQRSTUVWXYZ23456789`),
weights/biases as static tables in `bitmaps.ts`. Lesson borrowed:
**static weight tables + a fixed-shape, binarised input** keep
inference dependency-free and auditable. The difference is deliberate:
we take *scalar statistics* instead of pixels, because our input is
an unlabelled stripe, not a cropped character (§3).

Note: `10-OPEN-DECISIONS-ROADMAP.md` was not present in this tree
(the handoff mentioned it; the lane base is `15a13a9`), so this doc
is written from the roadmap's description of the captcha NN
side-track plus the live amazecc fetch above. No behaviour here
depends on the missing file.

## 8. Test-pinning plan

- **Synthetic goldens:** generate a fixed-seed corpus of synthetic
  stripes (generator in the spike, re-seeded) and pin expected
  `present`/`keep` decisions per feature-vector; these become C unit
  tests next to `tests/test-goodix55a2.c` (registered as
  `drivers:goodix55a2`, Layer-0 style), with the model table checked
  byte-for-byte against the Python export.
- **Determinism:** fixed seed, fixed split, fixed feature order
  (`NN_GATE_FEATURES_V1`); a golden test asserts the C dot-product
  reproduces the Python probabilities for a set of hand-built
  feature vectors to 1e-9.
- **Regression pin:** with the flag OFF, all 28 existing
  `test-goodix55a2` cases must pass unchanged; with it ON, the
  scalar gates must still fire identically when the NN table is
  replaced by a constant-`pass` table (i.e. the veto is the only
  behavioural delta).
- **Hardware gate (before any default-on or merge):** finger-present
  validation on a real 55a2 by a hardware owner, using the
  thresholds/MAD unchanged, measuring false-drop (kept good stripes
  vetoed) and false-keep rates against the current driver. Until
  then the gate stays OFF and this doc stays a design.

## 9. What remains before driver integration

1. Parent decides model class (logistic vs depth-3 tree) and whether
   presence and keep share one table or two; fit on a larger
   synthetic corpus with the 5/6-feature vectors of §2.
2. Hardware validation (§8) — **blocking**, requires a physical
   55a2 and a finger owner; no synthetic result substitutes.
3. Meson option + `GOODIX55A2_NN_GATE` wiring behind it (parent, not
   this lane), plus the golden C tests of §8.
4. Only then: consider default-on discussion. Threshold 26 / MAD 22 /
   Q13 stay untouched throughout.
