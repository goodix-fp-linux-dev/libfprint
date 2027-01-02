# Goodix TLS geometry/layout core + 55x4 second profile — spec

Status: **analysis/spec only**. No C file or meson file was changed in this
lane. Base: `lane-55x4` @ `a6a8fe1` (fork `SugeethJSA/libfprint`,
`goodix-tls-unification`). Reference snapshot for the 55x4 profile:
`/tmp/opencode/vyrm1n-55a2/libfprint/drivers/goodixtls/` (1465-line
`goodix55x4.c`, 82-line `goodix55x4.h`, `goodix511.c`/`.h`, `goodix.c`/`.h`,
`goodixtls.c`/`.h`). Current 55a2 pipeline in this tree:
`libfprint/drivers/goodix55a2.c` (2203 lines), `goodix55a2-image.c` (227),
`goodix55a2.h` (83), `goodix-tls-image.[ch]`, `goodix-tls-proto.[ch]`,
`goodix-tls-psk.[ch]`. Handoff inputs: `06-IMAGE-CORE-NEXT-STEP.md` §5 and
`01-research-reports/03-goodixtls-revival.md`.

Golden rules carried forward (do not violate in implementation): threshold
**26** and MAD **22** for 55a2, Q13 math in `goodix-tls-image.c` — never
change without hardware validation. 24 unit tests
(`./build/tests/test-goodix55a2 --tap`, `meson test --suite drivers
goodix55a2`) must stay green on both trees.

> ⚠️ **Corrections to prior notes.** The handoff §5 says the 55x4 path
> "squashes to 88×108-ish". That is stale: the current fork code uploads the
> *55a2 Windows* config, which yields **56×176 → 48×168 crop → 168×48
> stripes** (see §2). 88×108 survives only in the comment at
> `goodix55x4.h:44–48` describing the *old* GF3268 config. `rotate_frame()`
> is dead code (§4). `frame_ridge_validity()` is defined but never called
> (§4). Any plan built on 88×108 or on `rotate_frame()` being live would be
> wrong.

---

## 1. The two pipelines, end to end

### 1.1 55a2 (current, this tree)

| Stage | Code | Geometry / behaviour |
|---|---|---|
| Decrypt | `goodix55a2.c:663–745` `capture_run_state` / `CAPTURE_DECRYPT` | TLS record loop until exactly `GOODIX55A2_PLAINTEXT_SIZE` = 14788 bytes (`goodix55a2.h:17–21`). |
| Unpack | `goodix55a2-image.c:71–113` `goodix55a2_unpack_frame`, `unpack_group` at `:54` | Wire: **176 rows × 84 bytes**. Each row: 13 groups of 6 bytes → 52 pixels, then a 2-pixel tail using bytes 78, 79, 81 (byte 80 never read). Output is **transposed**: `image[(active_x+i)*176 + wire_y]` — a wire row becomes an output column. Decoded buffer: stride 176, extent 54 (x) × 176 (y), i.e. a 176×54 row-major image. Strict `packed_len != 14784` rejection. |
| Trailer | `goodix55a2.c:110, 724–726` | 4 bytes copied to `self->trailer` after the packed frame and **never read again** (grep confirms a single store). Treat as opaque/unverified. |
| Calibration | `goodix55a2.c:1281–1296`, `goodix-tls-image.c:39–78, 81–127` | 13-frame per-pixel median baseline + 3-frame stability gate (max deviation 24.0). |
| Correction | `goodix55a2.c:1751–1753` → `goodix_tls_image_flat_field` | Baseline subtraction + Q13 gain, clamp 4095. |
| Squash | `goodix55a2.c:1618` → `goodix_tls_image_normalize_u16` (`goodix-tls-image.c:161–207`) | 1%/99% percentile stretch computed over the interior (border 1), applied to all 176×54 pixels. Input is 12-bit `guint16`. |
| Crop | `goodix55a2-image.c:188–199` `goodix55a2_crop_stripe` | Crop **x=4, y=3** from 176×54 → **168×48** stripe. No transpose (already landscape). |
| Stripe contrast | `goodix55a2-image.c:201–205` → `goodix_tls_image_contrast_stretch` | Per-stripe **5/95** percentile stretch, `goodix-tls-image.c:209–240`. |
| Motion gate | `goodix55a2.c:1612–1638` `append_swipe_frame` | Mean-absolute-difference (integer mean) vs last kept stripe; drop if `< 22` (`GOODIX55A2_STRIPE_KEEP_MAD`, `goodix55a2.h:46`). First frame always kept. |
| Stack | `goodix55a2-image.c:214–227` `goodix55a2_assemble_swipe` | Edge-to-edge: `delta_y = idx==0 ? 0 : 48` (stripe height), `delta_x = 0`. No cross-correlation. Assembled image: 168 wide, height `n*48`. |
| Policy | `goodix55a2.c:2189–2197` | `img_width = 168`, `img_height = -1`, `bz3_threshold = 26`, `scan_type = SWIPE`, `temp_hot_seconds = -1`. |

### 1.2 55x4 (fork, `/tmp/opencode/vyrm1n-55a2/.../goodixtls/goodix55x4.c`)

| Stage | Code | Geometry / behaviour |
|---|---|---|
| Read | `goodix.c:1684` `goodix_tls_read_image` → `goodix_send_mcu_get_image` (`goodix.c:678`) | Sends cmd `0x20` (get image) and hands the decrypted payload to `scan_on_read_img` (`goodix55x4.c:862`). The callback's `len` is **ignored**; `decode_frame` reads exactly `GOODIX55X4_RAW_FRAME_SIZE` bytes. |
| Decode | `goodix55x4.c:528–546` `decode_frame` | **No header, no trailer, no row structure**: a flat loop `i += 6` over 14784 bytes → 2464 groups → 9856 pixels into a `SCAN_WIDTH×HEIGHT` (56×176) buffer, then a copy loop `frame[x + y*WIDTH] = uncropped[x + y*SCAN_WIDTH]` which is the **identity** because `SCAN_WIDTH == WIDTH == 56` (`goodix55x4.c:42–56`). Nibble math is byte-identical to `unpack_group`. |
| Background | `goodix55x4.c:607–631` `postprocess_frame`, called at `:883` | Per-pixel absolute difference against the single no-finger `empty_img` (abs-diff, not baseline-subtract-and-gain). Gated on `swipe_raw_mean(empty_img) > 500` (`:882`). |
| Squash+crop | `goodix55x4.c:718–730` `swipe_build_out`, called at `:886` | `v = frame[...] >> 4` (12-bit → 8-bit), clamped to 255 (dead clamp: 4095>>4 = 255). Crop **4 on every edge** from 56×176 → **48×168** (`GOODIX55X4_CROP`, `OUT_WIDTH/HEIGHT` at `:64–67`). |
| FPN + stretch | `goodix55x4.c:732–779` `swipe_fpn_stretch`, called at `:887` | 4-channel fixed-pattern equalization keyed on **row mod 4** (each channel's mean shifted to the global mean), then a **p10/p90** central-histogram stretch. Operates in place on the 48×168 buffer. |
| Stripe | `goodix55x4.c:803–831` `swipe_make_stripe`, called at `:908, 1025` | Fused transpose + **5/95** stretch: reads `out[x*48 + y]` for `x ∈ [0,168)`, `y ∈ [0,48)`, writes `stripe[x + y*168]`. The output buffer is therefore the **transpose** of the crop (48 wide × 168 tall → 168×48), with the same 5/95 percentile math as `goodix_tls_image_contrast_stretch`. |
| Motion gate | `goodix55x4.c:781–787` `swipe_out_diff` (== `goodix_tls_image_mean_abs_diff`); keep if `>= 22` (`GOODIX55X4_SWIPE_KEEP_STEP`, `:83`) | Same integer-MAD formula and same threshold 22 as 55a2, but compared against the last **kept** stripe and only after a motion phase. Finger presence is raw-mean based: `mean < baseline_mean − 350` (`GOODIX55X4_FINGER_DROP`, `:88`; baseline from the empty frame, upper-envelope EMA at `:943–961`). Static gate: MAD `> 12` (`:78`) for 4 frames. |
| Stack | `goodix55x4.c:919–928, 1057–1066` | Edge-to-edge: `delta_y = idx==0 ? 0 : GOODIX55X4_SWIPE_FRAME_H` (48). Same stack step as 55a2. |
| Policy | `goodix55x4.c:1439–1456` | `bz3_threshold = 24`, `img_width = 168`, `img_height = 0`, `scan_type = SWIPE`, `nr_enroll_stages = 6`, temp hot/cold 1800/540 s, `FPI_DEVICE_ALGO_NBIS` (fork-only field, removed upstream — do not port). |
| Empty frame | `goodix55x4.c:1175–1210` | Sub-SSM: FDT_UP → NAV_0 → get image → `decode_frame` into `empty_img`. |

### 1.3 Key numerical findings

- **Packed size: both are 14784 bytes** — but for different reasons.
  55a2: `176 rows × 84 bytes/row` (`goodix55a2.h:16–17`), plus a 4-byte
  trailer → 14788-byte plaintext. 55x4: `176 × 56 / 4 × 6` =
  `14784` bytes, no header, no trailer (`goodix55x4.c:55–56`).
  Row stride 84 is shared; the *interpretation* differs (13 groups +
  2-pixel tail vs 14 groups, sequential).
- **Squash geometry:** 55a2 176×54 → crop (4,3) → **168×48**.
  55x4 56×176 → crop 4-all-sides → 48×168 → transpose → **168×48**.
  Both end at the same stripe size; the transpose lives in decode for
  55a2 and in stripe creation for 55x4.
- **Stack step: 48** in both (`delta_y`), edge-to-edge, no registration.
- **Input depth:** both are 12-bit `guint16` frames. 55a2 squashes via
  1%/99% percentile normalization *after* flat-fielding; 55x4 squashes
  via `>>4` *before* FPN equalization. These are different algorithms and
  must not be conflated (§4).
- **MAD 22, min 12 stripes, max 60 stripes** are identical in both
  (`goodix55a2.h:43–45`; `goodix55x4.c:72–75, 83`). The 55a2 values are
  hardware-tuned; the 55x4 values were tuned on 55a2 hardware running
  the 55a2 config (see §5 blockers).

### 1.4 Config, OTP, PSK, firmware, LED, commands

- **Config blob: byte-identical.** `chip_config` (`goodix55a2.c:155–179`)
  and `goodix_55x4_config` (`goodix55x4.h:50–73`) are both 256 bytes and
  byte-for-byte equal (verified programmatically). The 55x4 header
  comment (`goodix55x4.h:44–48`) states this is the Windows 55a2 config,
  which defines the 56×176 scan window and 10 FDT zones; the old
  GF3268 config (88×108, 6 zones) was abandoned. The trailing `0xe8 0x58`
  is the config checksum. **Unverified:** the "10 zones" claim vs the
  26-byte FDT tables below (which encode 12 zones); and whether the blob
  is correct for a true 55b4/55a4 sensor (the fork device was a 55a2
  retrofitted with this config).
- **OTP:** 55a2 reads OTP (`0xa6`, `goodix55a2.c:983–995`), patches the
  tcode and FDT delta in the config and recomputes the checksum
  (`goodix55a2.c:827–875`). 55x4 never reads OTP (the
  `ACTIVATE_SET_ODP` state is commented out, `goodix55x4.c:380–383`) and
  uploads the static blob via `0x90` (`goodix55x4.c:398–403`). A 55x4
  port must decide: OTP patching is hardware-proven on 55a2 and absent
  on 55x4; porting OTP patching to 55x4 is plausible but **unverified**.
- **PSK:** identical identity. Zero-PSK hash
  `81 b8 ff 49 06 12 02 2a 12 1a 94 49 ee 3a ad 27 92 f3 2b 9f 31 41 18
  2c d0 10 19 94 5e e5 03 61` (`goodix55x4.h:37–41` ==
  `goodix55a2-secrets.c:28–31`), TLV flags `0xbb020007`
  (`goodix55x4.h:25`; `goodix-tls-psk.c:90`). 55x4 hardcodes the hash and
  `memcmp`s it, requiring flags `0xbb020007` and length 32
  (`goodix55x4.c:210–252`). 55a2 uses a fail-closed key file
  (`goodix55a2-secrets.c`) plus a consent-gated reset tool. The 55x4
  profile must adopt the 55a2 PSK handling, **not** the hardcoded check.
  PSK-read command is `0xe4` in both (`goodix55a2.c:1004`,
  `goodix55x4.c:230` sends `GOODIX_55X4_PSK_FLAGS`, 32 bytes).
- **Firmware / reset:** 55x4 accepts any `GF32*RTSEC_APP*` string
  (`goodix55x4.c:159–182`) and requires reset number **1024**
  (`GOODIX_55X4_RESET_NUMBER`, `goodix55x4.h:29`; check at
  `goodix55x4.c:184–208`). 55a2 requires the exact string
  `GF3206_RTSEC_APP_10056` (`goodix55a2.c:127, 936–938`) and does not
  check a reset number. The `GOODIX_55X4_FIRMWARE_VERSION`
  (`GF3268_RTSEC_APP_10041`, `goodix55x4.h:27`) is **defined but never
  checked**. Whether 1024 holds on 55b4/55a4 is unverified.
- **LED:** 55x4 sends `SetLed` cmd `0xc6`, one payload byte `0x00`,
  re-sent before every read while waiting (`goodix55x4.c:854–860`,
  `goodix.c:859+`); comments state the payload byte has no visible
  effect and orange is an MCU state. 55a2 uses cmd `0xae` with
  `{0x00,0x00,0x32}` (triple-blink-then-solid orange) /
  `{0x01,0x00,0x32}` (white) and a throttled state machine
  (`goodix55a2.c:191–192, 1844, 1901`). **Note the overlap:** in the fork
  `0xae` is also `GOODIX_CMD_QUERY_MCU_STATE` (`goodix_proto.h:48`).
  Whether 55a2's `0xae` LED use and 55x4's `0xae` query are the same
  command distinguished by payload, or a coincidence, is **unverified**
  and must not be assumed when unifying LED handling.
- **Command sets** (fork defines in `goodix_proto.h:31–56`): NOP `0x00`,
  get-image `0x20`, FDT down/up/mode `0x32/0x34/0x36`, NAV_0 `0x50`,
  sleep `0x60`, sleep-realtek `0x92`, idle `0x70`, write/read sensor
  register `0x80/0x82`, upload-config `0x90`, powerdown-freq `0x94`,
  enable-chip `0x96`, reset `0xa2`, read-OTP `0xa6`, firmware `0xa8`,
  query-MCU `0xae`, ACK `0xb0`, drv-state `0xc4`, SetLed `0xc6`,
  request-TLS `0xd0`, POV-image `0xd2`, TLS-established `0xd4`,
  preset-PSK write/read `0xe0/0xe4`. 55a2 uses the subset
  `0x20, 0xa8, 0xa2, 0xa6, 0xe4, 0xd0, 0x90, 0xc4, 0x36, 0xae` (LED),
  `0xe0` (PSK write, consent-gated). 55x4 additionally uses `0x00`
  (NOP), `0x96` (enable chip), `0x70` (idle), `0x50` (NAV_0),
  `0x32/0x34` (FDT down/up), `0xc6` (SetLed), `0x60/0x92` (sleep).
  FDT payload tables are 26 bytes = `{0x0c/0x0d/0x0e, 0x01}` + 12 ×
  `{0x80, threshold}` (`goodix55x4.c:1144–1163`); 55a2's `fdt_mode` is
  22 bytes = 10 zones (`goodix55a2.c:179–182`). 55x4 builds `fdt_down`
  dynamically from the live `fdt_mode` reply (`fdt_mode_base_cb`,
  `goodix55x4.c:485–517`); 55a2 sends a static table. Zone counts
  (10 vs 12) and the dynamic-vs-static choice are **unverified** for
  55b4/55a4.
- **511 (for contrast only):** `goodix511.c:45–52` — 64×80, SCAN_WIDTH 88,
  8-byte header + 5-byte trailer, `RAW_FRAME_SIZE` =
  `8 + 80*88/4*6 + 5` = 10573, single-frame PRESS, `bz3_threshold = 24`
  (`goodix511.c:687`), decode at `:411` (same nibble math, header/trailer
  skip), `squash_frame_linear` at `:441`. It is a third geometry instance
  for the descriptor (§2) but is **not** in scope for stage 2.

---

## 2. Geometry descriptor

One descriptor, carried by value (no heap allocation), describing the
packed→decoded and decoded→stripe layout. Policy (thresholds, MAD,
enroll stages, thermal) stays out of it.

```c
/* goodix-tls-image.h (proposed additions, §5) */
typedef enum {
  GOODIX_TLS_GEOM_WIRE_ROW_MAJOR = 0, /* wire rows map 1:1 to image rows */
  GOODIX_TLS_GEOM_WIRE_TRANSPOSED  = 1, /* wire row -> image column (55a2) */
} GoodixTlsImageWireOrientation;

typedef enum {
  GOODIX_TLS_INPUT_U16_SHIFT = 0,   /* >> shift, e.g. 55x4: >>4 */
  GOODIX_TLS_INPUT_U16_FLATFIELD = 1, /* flat-field + percentile normalize (55a2) */
} GoodixTlsImageInputKind;

typedef struct {
  /* --- packed wire format --- */
  guint packed_group_bytes;     /* bytes per group: 6 for all profiles */
  guint pixels_per_group;       /* pixels per group: 4 */
  guint groups_per_row;          /* full 6-byte groups per wire row */
  guint tail_pixel_count;       /* extra pixels after last full group: 55a2=2, 55x4=0 */
  guint8 tail_byte_offsets[4];  /* byte offsets in row for the tail pixels;
                                   0xff = byte unused (55a2: {78, 79, 0xff, 81}) */
  guint row_bytes;              /* bytes per wire row: 84 for both */
  guint wire_rows;               /* 176 for both */
  guint header_bytes;            /* leading bytes to skip: 55a2=0, 55x4=0, 511=8 */
  guint trailer_bytes;           /* trailing bytes after packed frame: 55a2=4, 55x4=0, 511=5 */

  /* --- decoded u16 image --- */
  guint width;                  /* decoded buffer stride (row length) */
  guint height;                 /* decoded buffer rows */
  GoodixTlsImageWireOrientation wire_orientation;
  GoodixTlsImageInputKind input_kind;
  guint squash_shift;           /* >> shift for U16_SHIFT (55x4: 4); unused otherwise */

  /* --- crop -> stripe --- */
  guint crop_x, crop_y;          /* drop this many pixels on each side */
  guint stripe_width, stripe_height;
  gboolean stripe_transpose;     /* transpose cropped buffer when building stripe */
  guint stack_step;              /* delta_y between successive stripes (= stripe_height) */
} GoodixTlsImageGeometry;
```

### 2.1 Instance: 55a2 (GF3206, `goodix55a2.h:14–21, 31–45`)

```c
static const GoodixTlsImageGeometry goodix55a2_geometry = {
  .packed_group_bytes = 6,
  .pixels_per_group   = 4,
  .groups_per_row     = 13,            /* 13*4 = 52 pixels from full groups */
  .tail_pixel_count   = 2,             /* pixels from bytes 78, 79, 81 */
  .tail_byte_offsets  = { 78, 79, 0xff, 81 },
  .row_bytes          = 84,            /* GOODIX55A2_WIRE_ROW_BYTES */
  .wire_rows          = 176,           /* GOODIX55A2_IMAGE_WIDTH */
  .header_bytes       = 0,
  .trailer_bytes      = 4,             /* GOODIX55A2_FRAME_TRAILER_SIZE */
  .width              = 176,           /* GOODIX55A2_IMAGE_WIDTH (stride) */
  .height             = 54,            /* GOODIX55A2_IMAGE_HEIGHT (x extent) */
  .wire_orientation   = GOODIX_TLS_GEOM_WIRE_TRANSPOSED,
  .input_kind         = GOODIX_TLS_INPUT_U16_FLATFIELD,
  .crop_x = 4, .crop_y = 3,            /* GOODIX55A2_STRIPE_CROP_X/Y */
  .stripe_width = 168, .stripe_height = 48,
  .stripe_transpose = FALSE,
  .stack_step = 48,                    /* GOODIX55A2_STRIPE_HEIGHT */
};
```

Derived packed size: `row_bytes * wire_rows` = 84 × 176 = **14784**
(`GOODIX55A2_PACKED_FRAME_SIZE`); plaintext = packed + trailer = 14788.

### 2.2 Instance: 55x4 (fork `goodix55x4.c:42–67`, `goodix55x4.h`)

```c
static const GoodixTlsImageGeometry goodix55x4_geometry = {
  .packed_group_bytes = 6,
  .pixels_per_group   = 4,
  .groups_per_row     = 14,            /* 56 pixels / 4 */
  .tail_pixel_count   = 0,
  .tail_byte_offsets  = { 0xff, 0xff, 0xff, 0xff },
  .row_bytes          = 84,            /* 14 groups * 6 */
  .wire_rows          = 176,           /* GOODIX55X4_HEIGHT */
  .header_bytes       = 0,
  .trailer_bytes      = 0,             /* decode reads exactly RAW_FRAME_SIZE */
  .width              = 56,            /* GOODIX55X4_WIDTH */
  .height             = 176,           /* GOODIX55X4_HEIGHT */
  .wire_orientation   = GOODIX_TLS_GEOM_WIRE_ROW_MAJOR,
  .input_kind         = GOODIX_TLS_INPUT_U16_SHIFT,
  .squash_shift       = 4,             /* >>4 in swipe_build_out */
  .crop_x = 4, .crop_y = 4,            /* GOODIX55X4_CROP (all edges) */
  .stripe_width = 168, .stripe_height = 48,
  .stripe_transpose = TRUE,            /* swipe_make_stripe */
  .stack_step = 48,                    /* GOODIX55X4_SWIPE_FRAME_H */
};
```

Derived packed size: `row_bytes * wire_rows` = 84 × 176 = **14784**
(`GOODIX55X4_RAW_FRAME_SIZE`, `176*56/4*6`). The two profiles share
`row_bytes` and `wire_rows` and differ only in `groups_per_row`,
`tail_*`, orientation, crop, squash kind and `stripe_transpose`. This is
why one unpack routine can serve both — but the *row* structure must be
kept even for 55x4, whose flat loop happens to be equivalent only
because `SCAN_WIDTH == WIDTH`.

**511 sketch (not stage 2):** `groups_per_row = 88/4 = 22`,
`row_bytes = 132`, `wire_rows = 80`, `header_bytes = 8`,
`trailer_bytes = 5`, `width = 64`, `height = 80`, crop 0 (single-frame
PRESS, no stripe). Unverified; do not encode until a 511 device exists.

**Flag — byte 80 in the 55a2 tail.** `unpack_frame` reads rows 78, 79 and
81 and never 80 (`goodix55a2-image.c:106–110`). The descriptor encodes
this as `0xff` (unused). Whether byte 80 carries a third tail pixel or is
padding is **unverified**; the golden tests must pin "byte 80 ignored".

---

## 3. What generalizes, what stays profile-specific

### 3.1 Generalize into `goodix-tls-image.[ch]` (additive only)

| Source | Verdict | Notes |
|---|---|---|
| `unpack_group` nibble math (`goodix55a2-image.c:54`; `goodix55x4.c:533–539`) | **Generalize** | Identical in both (and in 511, `goodix511.c:419–423`). Expose as `goodix_tls_image_unpack_group` + descriptor-driven `goodix_tls_image_unpack_frame` (§5). |
| `squash` `v/16` (`goodix55x4.c:526`) / `>>4` in `swipe_build_out` (`:718`) | **Generalize** as shift-squash | Same operation; 55a2 never uses it. Add `goodix_tls_image_shift_u16` or fold into crop. |
| `swipe_make_stripe` transpose (`goodix55x4.c:824–829`) + 5/95 stretch | **Generalize** | The stretch is byte-identical to existing `goodix_tls_image_contrast_stretch` (5/95, `lo==0` guard, `hi<=lo → hi=lo+1`). Split into transpose (descriptor-driven) + existing stretch. |
| `swipe_out_diff` (`goodix55x4.c:781`) | **Already generalized** | `goodix_tls_image_mean_abs_diff`. |
| `swipe_raw_mean` (`goodix55x4.c:710`) | **Generalize** | Plain mean over `pixel_count` u16 values. |
| `postprocess_frame` abs-diff (`goodix55x4.c:607`) | **Generalize** as `goodix_tls_image_background_abs_diff` | Distinct from `flat_field` (which subtracts baseline and applies Q13 gain). Keep both; do not merge. |
| `swipe_fpn_stretch` FPN part (`goodix55x4.c:732–758`) | **Generalize** (parameterize channel count) | Row-mod-4 channel mean equalization. 55a2 does not use it. |
| `swipe_fpn_stretch` p10/p90 part (`:760–778`) | **Generalize** as parameterized percentile stretch | Existing `contrast_stretch` is hard-coded 5/95. Add `goodix_tls_image_percentile_stretch(img, n, lo_pct, hi_pct)`; keep the 5/95 wrapper. |
| `frame_ridge_validity` (`goodix55x4.c:661`) | **Generalize only if revived** | Autocorrelation quality gate (shifts 4..15, both axes). **Currently dead** — no call site. Port only as an opt-in gate; do not resurrect silently. |
| `squash_frame_linear` (`goodix55x4.c:576`) | **Do not generalize as-is** | Min/max stretch over the whole frame. 55a2's `normalize_u16` is 1%/99% over the interior — different algorithm, different edge handling. Keep as a separate `goodix_tls_image_linear_squash_u16` only if a profile actually needs it; the active 55x4 path does not use it. |
| `rotate_frame` (`goodix55x4.c:552`), `goodix_cmp_short` (`:548`), `get_pix` (`:519`), `squash_frame` (`:562`) | **Drop** | All dead (no call sites; `rotate_frame`'s `buff[x*WIDTH+y]` indexing is also geometrically wrong for 56×176). The live transpose is the inline one in `swipe_make_stripe`. |
| `process_frame` (`:634`), `save_frame` (`:644`), `frame_ridge_validity` callers, `CAP_FRAMES` (`:57`), `SWIPE_WAIT_FRAMES` (`:77`) | **Drop** | Unused by the active swipe path (`process_frame`/`save_frame` only feed the legacy single-frame path; the wait-frames cap is hard-coded 700 in `scan_on_read_img`, not the macro). |
| `swipe_build_out` crop (`:718`) | **Generalize** as descriptor crop | Same shape as `goodix55a2_crop_stripe`, plus the `>>4` squash. One `goodix_tls_image_crop_to_stripe` handling both crop offsets and the optional transpose. |
| Stripe stack `delta_y` | **Generalize** as `stack_step` | Both set `delta_y = idx==0 ? 0 : stripe_height`. One helper `goodix_tls_image_assign_stack_deltas(frames, step)` or fold into `assemble_swipe` wrappers. `fpi_assemble_frames` itself is core libfprint and unchanged. |

### 3.2 Stays profile-specific

- **Transport / SSM / TLS pump**: 55a2's memory-BIO pump
  (`goodix55a2.c:549–745`) vs the fork's socketpair+pthread server
  (`goodixtls.c`). The 55x4 profile must reuse the 55a2-style pump.
- **Activation sequence**: firmware check (exact vs `GF32*` prefix),
  reset-number check (1024 vs none), OTP read+patch vs static config,
  PSK handling (key file + consent vs hardcoded), enable-chip/idle
  steps, LED command (`0xae` vs `0xc6`).
- **FDT handling**: static `fdt_mode` table vs dynamic `fdt_down` from
  the live baseline (`goodix55x4.c:485–517`); FDT zone counts (10 vs 12).
- **Calibration**: 13-frame median + stability gate (55a2) vs single
  empty frame + abs-diff (55x4). These are *different* calibration
  models; the descriptor does not paper over this.
- **Finger gating**: 55a2 flat-field metrics (`mean`/`active_fraction`)
  vs 55x4 raw-mean drop + static/motion state machine + optional FDT
  mode B. The `GOODIX_SWIPE_FDT` env path (`goodix55x4.c:903–939`) is
  fork-only and should not be ported as-is.
- **Policy constants**: `bz3_threshold` (26 vs 24), `nr_enroll_stages`,
  thermal model, `FINGER_DROP 350`, `STATIC_THRESHOLD 12`,
  `MIN/MAX` stripe counts. Values that happen to coincide (12/60/22/48)
  must be re-tuned on real 55x4 hardware before being trusted (§6).

---

## 4. `27c6:55a2` ID collision — verdict

**Verdict: first-registered wins, and registration order is a build-time
artifact, not a code guarantee. The safe fix is to remove `0x55a2` from
the 55x4 id table (claim only `0x55b4`/`0x55a4`), not to rely on order.**

Evidence:

1. `fp-context.c:221–246` (`usb_device_added_cb`) iterates
   `priv->drivers` in order; default score is 50; a driver replaces the
   current winner only if `driver_score > found_score`
   (`if (driver_score <= found_score) continue;`). Neither driver
   implements `usb_discover` (grep: no hits in `goodix55a2.c` or
   `goodix55x4.c`), so **both always score 50 and the first one
   enumerated wins**, deterministically.
2. Enumeration order comes from `fpi_get_driver_types()`, generated by
   `libfprint/meson.build:195–216` in `supported_drivers` order, which
   follows the `drivers` list from `meson.build:257–264` (the default
   list has `goodix55a2` at `meson.build:127`). Adding `goodixtls55x4`
   *after* `goodix55a2` in the default list would make 55a2 win today,
   but an explicit `-Ddrivers=goodixtls55x4,goodix55a2` would silently
   reverse it. Order is therefore a foot-gun, not a contract.
3. **hwdb dedup is not runtime resolution.** `fprint-list-udev-hwdb.c`
   `print_driver` (`:152–195`) keeps a `printed` hash table and skips
   already-emitted IDs, after sorting drivers alphabetically by id
   (`driver_compare`, `g_array_sort` at `:232`). Alphabetically
   `goodix55a2` < `goodixtls55x4`, so the generated `autosuspend.hwdb`
   would attribute `55A2` to `goodix55a2` and `55B4`/`55A4` to the 55x4
   driver — regardless of `fp-context.c` order. But hwdb only controls
   autosuspend; it never binds a device. Also note the
   `whitelist_id_table` (`fprint-list-udev-hwdb.c:118–119`) already
   lists `55a4`/`55b4` (and `55a2` at `:117`) as "known unsupported";
   they are currently emitted under the whitelist section
   (`data/autosuspend.hwdb:371–372` for `55A4`/`55B4`). Adding the
   driver requires regenerating the hwdb (`ninja sync-udev-hwdb`,
   `libfprint/meson.build:340–351`) because the `udev-hwdb` test diffs
   it (`tests/test-generated-hwdb.sh`).
4. **Additional hazard:** the fork's 55x4 profile was validated only on
   a 55a2 device retrofitted with the 55a2 config. Claiming `0x55a2`
   for it does not add a distinct sensor — it adds a second, worse
   driver for the same silicon. A true GF3268 (88×108) device, if it
   ever appears, would need a different descriptor instance (§2) and
   would presumably present as `0x55b4`/`0x55a4`; that assumption is
   **unverified**.

**Resolution adopted by this spec:** the 55x4 driver (stage 2) claims
only `27c6:55b4` and `27c6:55a4`. `27c6:55a2` stays exclusively with
`goodix55a2`. If a `usb_discover` probe is ever added, it must return a
score strictly greater than 50 for a genuine 55x4 device and `0`
otherwise — never rely on list order.

---

## 5. Proposed API additions to `goodix-tls-image.[ch]`

Additive only. Existing symbols and their behaviour are unchanged
(55a2 wrappers in `goodix55a2-image.c` keep binding constants).
`goodix-tls-image.h` gains:

```c
/* --- geometry descriptor (see §2) --- */
typedef enum { GOODIX_TLS_GEOM_WIRE_ROW_MAJOR, GOODIX_TLS_GEOM_WIRE_TRANSPOSED } GoodixTlsImageWireOrientation;
typedef enum { GOODIX_TLS_INPUT_U16_SHIFT, GOODIX_TLS_INPUT_U16_FLATFIELD } GoodixTlsImageInputKind;

typedef struct {
  guint packed_group_bytes;          /* 6 */
  guint pixels_per_group;            /* 4 */
  guint groups_per_row;
  guint tail_pixel_count;
  guint8 tail_byte_offsets[4];       /* 0xff = unused byte */
  guint row_bytes;
  guint wire_rows;
  guint header_bytes;
  guint trailer_bytes;
  guint width;                       /* decoded stride */
  guint height;                      /* decoded rows */
  GoodixTlsImageWireOrientation wire_orientation;
  GoodixTlsImageInputKind input_kind;
  guint squash_shift;                /* >> shift for U16_SHIFT input */
  guint crop_x, crop_y;
  guint stripe_width, stripe_height;
  gboolean stripe_transpose;
  guint stack_step;                  /* delta_y between stripes */
} GoodixTlsImageGeometry;

/* Unpack one 6-byte group into 4 12-bit pixels (nibble layout shared by
 * all profiles). Tail pixels use the same math on a truncated group. */
void goodix_tls_image_unpack_group (const guint8 *packed, guint16 pixels[4]);

/* Decode a packed frame per @geom into @image (width*height u16).
 * Validates packed_len == header_bytes + row_bytes*wire_rows (+ trailer
 * bytes are skipped, never decoded). Errors on any mismatch. */
gboolean goodix_tls_image_unpack_frame (const GoodixTlsImageGeometry *geom,
                                        const guint8 *packed, gsize packed_len,
                                        guint16 *image, GError **error);

/* Crop a decoded 12-bit frame to a stripe: applies squash_shift (>> shift,
 * clamped to 255) then the crop rect, transposing if stripe_transpose.
 * For FLATFIELD inputs the caller supplies an already-squashed 8-bit
 * buffer; see goodix_tls_image_crop_stripe_8bit below. */
void goodix_tls_image_crop_stripe_u16 (const GoodixTlsImageGeometry *geom,
                                       const guint16 *src, guint8 *stripe);
/* Crop an 8-bit full frame (e.g. after normalize_u16) to a stripe,
 * transposing if requested. */
void goodix_tls_image_crop_stripe_8bit (const GoodixTlsImageGeometry *geom,
                                        const guint8 *full, guint8 *stripe);

/* Assign edge-to-edge stack offsets: first stripe delta 0, each next
 * delta_y += stack_step. Caller owns the fpi_frame list. */
void goodix_tls_image_assign_stack_deltas (GSList *frames, guint stack_step);

/* Mean of pixel_count u16 values (integer division). */
guint goodix_tls_image_raw_mean (const guint16 *frame, gsize pixel_count);

/* |frame - background| per pixel, in place; returns TRUE if any pixel
 * changed the result sum (sum != 0). Mirrors postprocess_frame. */
gboolean goodix_tls_image_background_abs_diff (guint16 *frame,
                                               const guint16 *background,
                                               gsize pixel_count);

/* Row-cycle FPN equalization: for each of @channels row classes
 * (y % channels), shift channel mean to the global mean, clamped 0..255. */
void goodix_tls_image_fpn_equalize (guint8 *img, guint width, guint height,
                                    guint channels);

/* Percentile contrast stretch on an 8-bit buffer: map the
 * @lo_percentile / @hi_percentile values to 0 / 255. Existing
 * goodix_tls_image_contrast_stretch remains the 5/95 entry point. */
void goodix_tls_image_percentile_stretch (guint8 *img, gsize n,
                                          gdouble lo_percentile,
                                          gdouble hi_percentile);

/* Ridge-periodicity quality score in [0,1]: max over shifts in
 * [min_shift, max_shift) of |normalized autocorrelation| on both axes.
 * Only for profiles that opt in; NOT wired into the 55a2 path. */
gdouble goodix_tls_image_ridge_validity (const guint8 *img,
                                         guint width, guint height,
                                         guint min_shift, guint max_shift);
```

Implementation notes (to preserve bytes): `unpack_group` must reproduce
the tail handling exactly — tail pixel 0 from offsets `[0]`/`[1]`, tail
pixel 1 from offsets `[3]`/`[0]>>4` (the 55a2 code reads `row[81]` as
the high nibble and `row[78]>>4` as the low nibble, skipping byte 80).
`percentile_stretch` must use the same `lo==0` guard and
`hi<=lo → hi=lo+1` fallback as the existing 5/95 function so
`contrast_stretch` can be re-implemented on top without changing
outputs. `fpn_equalize` must use `y % channels` (row classes), not
column classes. `ridge_validity`'s shift window and `fabs(ac/var)`
form must match `goodix55x4.c:661–705` exactly if it is ever enabled.

---

## 6. Staged plan

### Stage 1 — geometry core, 55a2 only (no new driver, no behaviour change)

1. Add the descriptor (§2) + the §5 functions to `goodix-tls-image.[ch]`.
   Refactor `goodix55a2_unpack_frame` and `goodix55a2_crop_stripe` to
   delegate to the descriptor versions, keeping the existing
   `goodix55a2_*` wrappers and macros. `goodix55a2_assemble_swipe`
   keeps its current `delta_y` assignment (or delegates to
   `assign_stack_deltas` with `stack_step = 48`).
2. Golden tests in `tests/test-goodix55a2.c`, additive:
   - `unpack_group` vectors: one 6-byte group → known 4 pixels
     (including the `0xf`/`>>4` nibble edges); tail group with byte 80
     set to a sentinel value to prove it is ignored.
   - `unpack_frame` descriptor equivalence: a synthetic 14784-byte
     frame through the new path byte-identical to the old
     `goodix55a2_unpack_frame`; bad-length matrix (`packed_len` 14783,
     14785, 14788-with-trailer) rejected.
   - Crop: full-coordinate mapping `stripe[y,x] = full[(y+3)*176 + (x+4)]`;
     corner/edge exclusion.
   - `percentile_stretch` 5/95 equals existing `contrast_stretch` on a
     fixed buffer; 10/90 on a fixed buffer matches a hand-computed
     expectation.
   - Stack deltas: 1, 2, and 60 stripes → heights 48, 96, 2880.
3. Gate: `./build/tests/test-goodix55a2 --tap` still `1..24` + new tests
   green; `meson test --suite drivers goodix55a2` green; no meson
   changes needed if the core `.c` is already in both source lists
   (`libfprint/meson.build:142–145`, `tests/meson.build:199–204`).
   **No** threshold, MAD or Q13 change.

### Stage 2 — 55x4 profile behind a feature flag

1. New driver `goodix55x4` (not `goodixtls55x4` — the fork's name would
   imply the socketpair base class): `libfprint/drivers/goodix55x4.c`
   (+ `.h` for the geometry instance), reusing `goodix-tls-proto`,
   `goodix-tls-psk` and `goodix-tls-image`. Transport/SSM pattern =
   `goodix55a2.c` (memory-BIO pump, per-exchange replies, strict
   checksums), **not** `goodix.c`/`goodixtls.c`.
2. Feature flag: **opt-in via meson `-Ddrivers=...,goodix55x4` only** —
   do not add to `default_drivers` until hardware-validated. The
   55x4 id table claims **only** `27c6:55b4` and `27c6:55a4` (§4).
   Regenerate `data/autosuspend.hwdb` and keep the `udev-hwdb` test
   green. Keep the 55x4 geometry instance in the driver file, not in
   the core (the core stays sensor-agnostic).
3. Port the live swipe path only: decode → `empty_img` abs-diff →
   `>>4` crop → FPN (4-row) + p10/p90 → transpose stripe + 5/95 →
   MAD keep (≥22) → edge-to-edge stack (step 48) → assemble. Drop all
   §3.1 dead code. Decide explicitly on `frame_ridge_validity` and
   FDT-mode B: port as an opt-in gate or drop — do not leave dead
   code. Adopt 55a2 PSK handling (key file, fail-closed); decide
   OTP-patch vs static config only after a capture (§7).
4. Tests: descriptor golden tests for the 55x4 instance (14784-byte
   synthetic frame → known u16 array; crop+transpose round-trip;
   FPN equalization on a 4-channel synthetic; stripe `delta_y`).
   Protocol tests reuse the shared `goodix-tls-proto` vectors.
5. Gate: 55a2 tests unchanged and green; new 55x4 tests green;
   `meson test --suite drivers` green with the driver enabled and
   disabled.

### Hardware revalidation checklist (55x4, blocking)

- [ ] Confirm USB PID on real hardware: is it `55b4`/`55a4`? Does the
      256-byte 55a2 config produce 56×176 (14784-byte frames) on it?
- [ ] Firmware string and reset number: is `1024` required, or was it a
      55a2-only value? (`goodix55x4.c:184–208`)
- [ ] PSK read reply: flags `0xbb020007`, length 32, hash equal to the
      zero-PSK hash? Does the device accept a non-zero PSK file?
- [ ] OTP presence and whether OTP-patching (tcode/FDT delta) is needed
      or harmful on this sensor.
- [ ] FDT: static tables (12 zones) vs dynamic `fdt_down` from the
      `fdt_mode` reply; empty-frame capture sequence (FDT_UP → NAV_0
      → image) reproduces a clean calibration frame.
- [ ] LED: which command actually lights it (`0xc6` vs `0xae`)?
- [ ] Swipe quality: genuine vs impostor bozorth scores; is
      `bz3_threshold = 24` right, or does the 55x4 sensor need 26?
      Re-measure `FINGER_DROP 350`, `STATIC_THRESHOLD 12`,
      `KEEP_STEP 22` on real captures before trusting them.
- [ ] Enroll (6 stages) and verify end-to-end via `fprintd`; cancel /
      deactivate without endpoint residue (55a2 pattern).
- [ ] Thermal behaviour: does `temp_hot_seconds = 1800` matter, or
      should 55x4 also use `-1` (always-on) like 55a2?

---

## 7. Unverified without hardware / captures (flagged)

1. Whether `27c6:55b4`/`55a4` devices exist with this exact 56×176
   geometry, or whether they use the old GF3268 88×108 layout.
2. Byte 80 in the 55a2 wire row (ignored by code; meaning unknown).
3. The 4-byte trailer after the 55a2 packed frame (stored, never read).
4. FDT zone counts: config comment says 10 zones, tables encode 12,
   55a2 `fdt_mode` encodes 10. Which is authoritative on 55x4 hardware?
5. `0xae` dual use (query-MCU vs LED) and `0xc6` SetLed semantics.
6. Reset number 1024, firmware prefix check, and PSK flags/hash on
   55b4/55a4 (all fork values came from one 55a2 unit).
7. OTP patching on 55x4; dynamic vs static `fdt_down`.
8. All 55x4 swipe tuning constants (`FINGER_DROP`, static threshold,
   keep step, min/max frames, `bz3_threshold = 24`) outside the 55a2
   hardware they were tuned on.
9. `frame_ridge_validity` thresholds (measured separation 0.7 vs 0.21
   was reported in a comment, not pinned by a test).
10. Whether `decode_frame`'s flat loop is safe if a future config makes
    `SCAN_WIDTH != WIDTH` (the identity copy would then drop columns).

---

## 8. Sources

- Fork 55x4: `goodix55x4.c` (1465 lines), `goodix55x4.h`,
  `goodix.c`, `goodix.h`, `goodix511.c`/`.h`, `goodixtls.c`/`.h`,
  `goodix_proto.h` — all under
  `/tmp/opencode/vyrm1n-55a2/libfprint/drivers/goodixtls/`.
- Current tree: `libfprint/drivers/goodix55a2.c`, `goodix55a2-image.c`,
  `goodix55a2.h`, `goodix-tls-image.[ch]`, `goodix-tls-proto.[ch]`,
  `goodix-tls-psk.[ch]`, `goodix55a2-secrets.c`, `libfprint/fp-context.c`,
  `libfprint/fprint-list-udev-hwdb.c`, `libfprint/meson.build`,
  `meson.build`, `data/autosuspend.hwdb`, `tests/test-goodix55a2.c`,
  `tests/meson.build`.
- Handoff: `06-IMAGE-CORE-NEXT-STEP.md` §5,
  `01-research-reports/03-goodixtls-revival.md` (collision §3.2, API
  drift §3.1, comparison §3.4).
