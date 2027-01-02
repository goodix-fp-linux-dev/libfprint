# Goodix 55a2 Enclave Touch Mode, Audit Fixes, and Calibration Notes (2027-01-02)

Branch: `goodix-tls-unification` (`libfprint`)  
Hardware: Goodix GF3206/GF3208 (`27c6:55a2`), physical sensor `176×54` (cropped to `168×48` stripe)  
Installed build at time of writing: `/usr/lib64/libfprint-2.so.2.0.0` (enclave matcher, `sha256: 22376a8199aeb3ee446f67d8a83b4dc8fdec5e0aac7f6ec39c955611f31e8245`)

---

## 1. Commits Pushed to `origin/goodix-tls-unification`

| Commit | Summary |
|---|---|
| `9cde280` | `fix(goodix-enclave)`: CORDIC `atan2` Q12 LUT, blur→Sobel wiring, 8-neighbour NMS, Q8 coord mask (`0xfffffff0u`), 4×4 descriptors, `0x93` TLV stride `+1`, mutual-best + modal-bin recenter + outlier filter + geometric consistency, `submit_swipe()` reading assembled image instead of blank `self->raw` |
| `8184176` | `fix(goodix55a2)`: restore `GOODIX55A2_CAPTURE_INTERVAL_MS` to `56 ms` |
| `6e8eb74` | `fix(goodix)`: Windows validation audit fixes (17 files) + switch `HAVE_GOODIX_ENCLAVE` path to `FP_SCAN_TYPE_PRESS` single `168×48` touch mode (`GOODIX_ENCLAVE_ACCEPT_THRESHOLD = 0.45`) |
| `2ec2299` | `fix(goodix55a2,fpi-device)`: best-frame touch selection over 3 polls for marginal touches, `16` enroll stages (`GOODIX_ENCLAVE_ENROLL_MAX_FRAMES`), and `g_usb_device_close()` on error in `fpi_device_open_complete()` |
| `0a129d8` | Persistent calibration cache (`/var/lib/fprint/goodix55a2-calibration.bin`), keep cached baseline when validation deviates during open, and `calibration_baseline_looks_empty()` guard |
| `317fa83` | `fix(goodix-enclave)`: signed 2D rigid-vector consistency (`θ` and `θ+π`) + `GOODIX_ENCLAVE_ACCEPT_THRESHOLD = 0.25` |
| `e36955e` | `fix(goodix-enclave)`: increase `GOODIX_ENCLAVE_MAX_FEATURES` `60 → 96` and pair cap `32 → 48` (keeping `NMS=6`, `threshold=0.25`) |
| `08d6b45` | `tools(goodix55a2)`: add read-only POV probe (`tools/goodix55a2/pov_probe.py`) and document POV protocol |
| `6e87f5b` | `feat(goodix-tls)`: lift shared calibration cache into `goodix-tls-image.{h,c}`, fix `goodix5125` Chicago `ImageBase` capture, and add missing `openssl` entries in `meson.build` |
| *(this commit)* | `feat(goodix-tls)`: wire shared calibration cache into `goodix55x4`, `goodix5f10`, `goodix511`, and `goodix581a`; fix `SCAN_CALIBRATE_STASH` stalls (`5f10`, `511`), `g_memdup2` (`581a`), and `G_GSIZE_FORMAT` (`55x4`); tag `goodix-55a2-stable-2027-01-02` |

*(An older unused copy exists at `/usr/local/lib64/libfprint-2.so.2.0.0`, Jan 1 16:24; `ldconfig` and `fprintd` load `/usr/lib64/libfprint-2.so.2.0.0`.)*

---

## 2. Dual-Boot Windows PSK

- Recovered read-only from the Windows install using `python3-impacket` and saved to `/etc/goodix55a2/psk.hex` (`0600 root:root`).
- Verified `SAME` against sensor PSK hash via `goodix55a2-psk-tool check --psk-file /etc/goodix55a2/psk.hex`.
- Do **not** overwrite the sensor PSK — Windows Hello and Linux share it.
- Observed firmware string quirk: journal logs reported both `GF3208_RTSEC_APP_10062` (10:50:25) and `GF3206_RTSEC_APP_10062` (subsequent opens). Harmless so far; worth checking if firmware version packet occasionally flips a bit/byte.

---

## 3. Why Windows Feels Like Touch Even on a `176×54` Strip

From static RE (`re_wbdi/FINDINGS.md`, `re_engine/REPORT.md`):
- Physically, `27c6:55a2` is a narrow **`176×54`** strip (`14,784` packed bytes + `4`-byte trailer = `14,788`), not a `108×88` square pad.
- Windows (`Wbdi.dll` → `GoodixEngineAdapter.dll` → `AdapterEnclave.signed.dll`) hands **one `176×54` frame per capture** to the engine/SGX enclave. The enclave performs content-based stitching/merging (`AlgFormatImage`, `AlgIdentifyFeatureSet`, `AlgMergeFeature`, `"update stitch info"`) across multiple placements/edges.
- Previously, `goodix55a2.c` used `FP_SCAN_TYPE_SWIPE`, requiring ≥ `12` distinct stripes (`≥ 576` rows) stacked edge-to-edge with a fixed `48`-row step and zero correlation. This caused frequent `verify-swipe-too-short` errors and `y`-stretch mismatches across swipe speeds.

---

## 4. Benchmarks & Live Hardware Results

### 4.1 Final Swipe Debug Run (Before Touch Switch, Threshold `0.40`)
- Genuine right index `swipe_00` (`168×576`): `sub[3] = 0.4575` → **match**
- Genuine right index `swipe_01` (`168×1104`): `sub[5] = 0.3890` → no-match
- Genuine right index `swipe_02` (`168×576`): `sub[1] = 0.5218` → **match**
- Wrong finger `swipe_03` (`168×1152`): **`0.0000` on all 12 subtemplates** → **no-match**
- **6 attempts** rejected with `verify-swipe-too-short` (`5–10` stripes, needed `12`).

### 4.2 Offline Single-Frame (`168×48`) Touch Benchmark (Sliced from `swipe_00..03.pgm`)
- Features/frame: avg `53–60` (min `18–56`).
- Genuine cross-capture (`R0`/`R2` vs `R1`): max **`0.832`**, `R0` avg best **`0.500`** (`6/12 ≥ 0.45` and `≥ 0.50`).
- Impostor (`OTHER` vs `R1`, **1,128 pairs**): avg `0.0117`, max **`0.390`**, **`0/1,128 ≥ 0.40`** and **`0/1,128 ≥ 0.45`**.
- `GOODIX_ENCLAVE_ACCEPT_THRESHOLD` set to **`0.45`**.

### 4.3 Live Touch Test #1 (`12` stages, immediate submit, `threshold 0.45`)
- **Enroll:** 13 taps in `13.59 s` (median gap `1.11 s`), `51–60` feats/tap, `0` retries, `0` USB errors. Template `7`: `40,445` B, `12` subtemplates, LOO **`11/12 ≥ 0.45`** (`0.462–0.817`).
- **Verify:**
  - Genuine: **`6/10`** matched (`0.529, 0.646, 0.622, 0.709, 0.673, 0.641`).
    - Miss #3 (`32` feats): half-touch (`sat0 = 0.43`, `mean = 83.0`) → `0.000`.
    - Miss #9 (`31` feats): light press (`mean = 65.3`) → `0.000`.
    - Miss #4 (`60` feats): `0.198` (un-enrolled placement).
    - Miss #7 (`60` feats): `0.387` (`6` nonzero subtemplates `0.20–0.39`).
  - Wrong fingers (`#11`, `#12`): **`0.000` on all 12 subtemplates** (`2/2` rejected).

### 4.4 Live Touch Test #2 (`16` stages + best-frame selection, `threshold 0.45`)
Best-frame rule (`goodix55a2.c`):
- Strong frames submit immediately (`nfeats ≥ 48`, `mean ≥ 100`, `sat0 ≤ 20%`).
- Marginal frames sample up to `3` pressed frames and emit the best (`nfeats × 100 − sat0% × 80 + min(mean, 150) / 2`).
- On early lift or max frames (`8`), emit best captured frame if `nfeats ≥ 12`; otherwise retry `CENTER_FINGER`.

Results:
- **Enroll:** 17 taps in `17.04 s` (median gap `0.65 s` — faster per tap than Test #1). Template `7`: `53,533` B, `16` subtemplates. Best-frame resampling triggered once (`feats=42→41`, `score 1934→1999`).
- **Verify:**
  - Every tap had **`52–60` features**, `sat0 = 0.05–0.09` (no more light/half-touch failures).
  - Genuine: **`5/8`** matched (`0.465, 0.626, 0.535, 0.524, 0.451`); misses: `0.266`, `0.387`, `0.263`.
  - Wrong finger (`#9`): **`0.196` → no-match**.

### 4.5 Combined 51-Frame Touch Benchmark (`touch_dumps` + `touch2_dumps`)
- All 3 wrong-finger captures vs all 48 genuine frames (**144 pairs**): max **`0.202`**, **`0/144 ≥ 0.30`**, **`0/3` false accepts**.

| Threshold | V1 (10) | V2 (8, incl. `E[16]`) | Impostor pairs (144) | Impostor best (3) |
|---:|---:|---:|---:|---:|
| `0.30–0.38` | `7/10` | `7/8` | `0/144` | `0/3` |
| `0.40–0.45` | `6/10` | `7/8` | `0/144` | `0/3` |
| `0.50` | `6/10` | `5/8` | `0/144` | `0/3` |

---

## 5. Bugs Fixed After Live Testing

1. **USB handle leak on failed open (`libfprint/fpi-device.c`):**
   - `fp_device_open()` calls `g_usb_device_open()` before calling the driver's `dev_open()`.
   - When `dev_open()` failed (e.g., calibration unstable), `fpi_device_open_complete()` returned the error without calling `g_usb_device_close()`. Every subsequent open failed permanently with `Device 27c6:55a2 is already open` until `fprintd` restarted.
   - Fix (`2ec2299`): close `priv->usb_device` inside `fpi_device_open_complete()` when `error != NULL`.
2. **Post-capture state warning (`libfprint/fpi-image-device.c`):**
   - Synchronous matchers can begin deactivating inside `fpi_image_device_minutiae_detected()`. Guarded the trailing `AWAIT_FINGER_OFF` transition with `if (priv->state == FPI_IMAGE_DEVICE_STATE_CAPTURE)` (`6e8eb74`), eliminating `DEACTIVATING -> AWAIT_FINGER_OFF`.
   - *(Note: one harmless `Deactivating image device while it is not idle` warning still appears on the final enroll stage.)*
3. **Calibration persistence & finger-on open (`libfprint/drivers/goodix55a2.c`):**
   - Previously, `calibration_cached` lived only in RAM and was discarded on validation deviation — so resting a finger on the power-button sensor during open caused `goodix55a2` to throw away the good baseline and try to rebuild calibration on top of the finger (failing after 3 attempts with `median deviation 32.6, max 1120.9; limit 24.0`).
   - Now persists the baseline to **`/var/lib/fprint/goodix55a2-calibration.bin`** (`0600`, writable under `fprintd.service`'s `ProtectSystem=strict` + `StateDirectory=fprint`), validated by magic `GX55A2CL`, version `1`, `176×54` dimensions, OTP `tcode`/`fdt_delta`, and SHA-256.
   - When a cached baseline exists and validation frames deviate (likely finger on sensor), keeps the cached baseline and completes open immediately so `scan_run_state()` handles the touch.
   - **Follow-up bug caught live:** the very first uncached open (`11:23:43`) ran while a finger was resting on the sensor and cached the **fingerprint itself** as the baseline (`inner mean=1465.4, std=271.6, min=803`), causing every empty-sensor frame to false-trigger `CAPTURE` → `verify-finger-not-centered` loop.
   - Clean empty baseline captured (`11:25:28`): `inner mean=2577.3, std=124.3, min=1994` (`GOOD - BAD` median `+1,179` counts; empty idle frames immediately read `mean=0.96–5.20, active=0.000`).
   - Added `calibration_baseline_looks_empty()` (`mean >= 1900.0 && std <= 210.0`) checked in **both** `calibration_cache_load()` and `calibration_cache_save()`, so a finger-polluted baseline can never be loaded or cached.

---

## 6. Known Open Items / Not Yet Implemented

- **Windows POV (Power-On Verification):** firmware-buffered one-key-boot image (`McuParseTlsPov` / `PovImageCheck` / `ClearPOVImage` in `Wbdi.dll`) used by Windows to authenticate from the initial power-button press without a second tap. Not implemented in Linux yet.
- **Host-only feature & TLV format:** `GoodixEnclaveFeature` (`orientation` at `+0x08`, not Windows `+0x06`) and template TLV (`0x86` tag, etc.) are incompatible with Windows `AdapterEnclave` templates.
- **Full `GEA 0x92430` quality parity:** `0xB4770` morph mask, `0x92250` raw score, `0x927C0` variance scaling, and gap attenuation are still open (flat low-contrast guard is in place).
- **Pre-existing format warning:** `goodix55a2.c:353` (`exchange_consume_reply`) logs `G_GSIZE_FORMAT` with `guint self->rx_buffer->len`.
- **Previous USB disconnect issue (Jan 1):** stochastic disconnect inside `0x20` (`C_IMG`) even on standalone Python bridge; has not recurred since booting Windows and returning on Jan 2.
- **Test coverage:** `GOODIX_ENCLAVE_ACCEPT_THRESHOLD = 0.45` is calibrated on one user's `27c6:55a2` captures (51 touch frames, 3 wrong fingers) and still needs broader multi-finger validation.
- **Cleanup note:** if ever needing to force fresh recalibration, delete `/var/lib/fprint/goodix55a2-calibration.bin`.

---

## 7. Signed 2D Rigid-Vector Matcher Upgrade (`threshold = 0.25`)

Replaced scalar distance consistency (`fabs(da - db) <= tol`) in `score_subtemplate()` (`goodix-enclave.c`) with signed 2D rotated-vector consistency (`R(θ) * (pb - pb0) ≈ (pa - pa0)` for both `θ` and `θ + π`), recovering the modal Q12 orientation offset from the 9-bin histogram.

### Offline Stress Test (Unmodified Production `goodix-enclave.c`, `threshold = 0.25`)
- **Wrong-finger pairs** (`53 genuine × 28 wrong × 2 dirs = 2,968`): `nonzero = 3/2,968`, **max `0.2024`**, **`0/2,968 ≥ 0.25`**.
- **Random noise pairs** (`50 × 28 = 1,400`): **`0/1,400` nonzero, max `0.0000`**.
- **Genuine live touches (`V1+V2+V3 = 23`):** **`17/23`** (`V1 6/10`, `V2 7/8`, `V3 4/5`; **`17/21 = 81%`** on non-partial presses).

### Live Verification (`rigid-debug.log`, no re-enroll, `sha256: c3020c1e…`)
- **Normal taps (#1, #3, #7):** **`3/3` matched** (`0.385`, `0.318`, `0.324`).
- **Pre-resting taps (#2, #4, #5, #6):** **`2/4` matched** (`#5 = 0.385`, `#6 = 0.320`); misses were the heaviest presses (`#2` `dev 1150.4 → 0.000`, `#4` `dev 927.5 → 0.203`).
- **Wrong fingers (#8–#11):** **`4/4` rejected — literal `0.000` across all `64` subtemplate comparisons**.
- **0** calibration errors, **0** `already open` errors, **0** `verify-finger-not-centered`, **0** USB disconnects.

### Next Recall Levers (if pushing past ~80–85%)
1. **Heavy-press distortion:** inspect `rigid_dumps/touch_01.pgm` (`dev 1150.4`) and `touch_03.pgm` (`dev 927.5`) — test whether skin squash shifts keypoints or flattens contrast, and whether a slightly wider `tol` (e.g. `4.5–5.0 px`) or `1-way 1-to-1` pairing recovers `#2`/`#4` without raising impostor max.
2. **Broader enrollment coverage:** `20–24` subtemplates or merging high-confidence verified presses into the gallery (adaptive enrollment, like Windows Hello).
3. **1 silent retry on first `no-match`** while the finger remains pressed.

---

## 8. `MAX_FEATURES = 96, pair cap = 48` Upgrade (`NMS = 6`, `threshold = 0.25`)

Raising `GOODIX_ENCLAVE_MAX_FEATURES` from `60` to `96` and the mutual-best pair cap from `32` to `48` stops the top-60 cutoff from dropping ridge peaks under shifted/heavy presses.

### Offline Stress Test
- **`MAX=96, NMS=6, CAP=48`** (shipped):
  - **Genuine (`31` live touches):** **`24/31`** (`V1 7/10`, `V2 7/8`, `V3 5/6`, `V4 5/7`) — up from `20/31` (`6/10, 7/8, 4/6, 3/7`).
  - **`6,510` wrong-finger pairs:** **`0/6,510 ≥ 0.25`** (live wrong fingers **`0.000`**, `allI(868)` max **`0.178`**).
  - **`1,400` random noise pairs:** **`0/1,400` nonzero, max `0.0000`**.
  - *(Note: `pretouch_dumps/touch_03.pgm`, which scored `0.000` at 60 features, matched right index `swipe_01` at **`0.792`** with 96 features.)*
  - *(Rejected `NMS=5` because 4 real wrong-finger pairs landed at `0.251–0.259`; rejected `NMS=4` due to `adIMP = 0.622`.)*

### Live Verification (`f96-debug.log`, fresh 16-stage enroll, `sha256: 41a6e00b…`)
- **Enroll:** 17 taps in `15.6 s`, `52–82` features/tap, `0` retries, `0` USB/calibration errors.
- **Normal presses (#1, #2, #3; #2/#3 pre-resting):** **`3/3` matched** (`0.692`, `0.788`, `0.456`).
- **Angled presses (#4, #5, #6):** **`1/3` matched** (`#5 = 0.382`; extreme angle/edge tilts `#4 = 0.000`, `#6 = 0.000` with `sat0=25%`).
- **Wrong fingers (#7, #8):** **`2/2` rejected — `0.000` across all `32` subtemplate comparisons**.

### Cross-Device Reuse Notes
- **`goodix-enclave` (`libfprint/drivers/goodix-enclave/`):** completely hardware-agnostic (takes any 12-bit/widened grayscale `(width, height)` frame). Currently wired only to `goodix55a2` via `-Dgoodix55a2-matcher=enclave`, and `HAVE_GOODIX_ENCLAVE` is global in `fpi-print.c` / `fpi-image-device.c` — so other Goodix TLS drivers (`goodix55x4`, `goodix511`, `goodix5125`, `goodix53x5`, `goodix53xd`, `goodix5503`, `goodix581a`, `goodix5e0a`, `goodix5f10`, `goodix533c`, `gxfp5130`) can opt in via a per-driver meson option or algorithm selection without rewriting the matcher.
- **`fpi_device_open_complete()` USB-close fix (`2ec2299`):** applies automatically to **all** USB drivers in `libfprint`.
- **Calibration cache (`0a129d8`):** pattern is reusable; current path/magic/empty-sensor thresholds (`mean >= 1900, std <= 210`) are GF3206/`55a2`-specific and should be parameterized per sensor profile if lifted into `goodix-tls-image`.

---

## 9. Windows POV (Power-On Verification) Protocol & Probe

Static disassembly of `Wbdi.dll` (`Goodix_3.1.581.517`, `McuImpl.c` / `PovImpl.c`):

| Opcode | Function (VA) | Payload | Purpose |
|---|---|---|---|
| `0xAC` | `McuSetPovCfg` (`0x1800a86f0` / vtable `0x208298`) | `0x28` (40) bytes | Enables MCU power-button buffering (`remote-wakeup` flag bit `0x10`, chip type, `0x020a`, `0x0305`/`0x030a`) |
| `0xD6` | `PovImageCheck` (`0x1800a9970` / vtable `0x208fd0`) | `00 00` (2 bytes, 500 ms timeout) | Queries whether a buffered POV image is available |
| `0xD2` | `McuGetPovImage` (`0x1800a6100` / vtable `0x2081f0`) | `00 00` (2 bytes) | Fetches the TLS-encrypted POV image (`0xB2` record path) |
| `0xAE` | MCU state / LED mux | `00` (1 byte) | State query (LED pattern uses 3-byte payload `00 00 32`) |

### Live Read-Only Probe (`GF3206_RTSEC_APP_10062`)
- `0xA8 (00)` → `GF3206_RTSEC_APP_10062\x00`
- `0xD6 (00 00)` → `ff` (1 byte) — **command is supported by firmware** (no timeout/error; `0xff` means no POV image waiting)
- `0xAE (00)` → `01 00` (2 bytes)

### Diagnostic Tool
Added read-only [pov_probe.py](file:///home/sugeethjsa/goodix-work/libfprint/tools/goodix55a2/pov_probe.py) (`--try-d2` only sends `0xD2` if `0xD6 != 0xff`; never writes `0xAC` or modifies PSK).

### Next Steps for POV Integration
1. Run `sudo systemctl stop fprintd && sudo python3 tools/goodix55a2/pov_probe.py --try-d2 && sudo systemctl start fprintd` right after a **cold boot or wake** with your right index finger held on the power button (before invoking `fprintd-verify`).
2. Record the exact non-`0xff` `0xD6` reply and `0xD2` packet framing (likely `0xB2` TLS image record after `0xD0`/`0xD4`).
3. Note whether `0xAC` persists across cold boot from Windows or needs to be sent by Linux during `dev_close()` / suspend.
4. Once confirmed, wire single-use POV consumption into `goodix55a2.c` (`dev_open()` after TLS + cached baseline → `0xD6` → `0xD2` → decrypt/flat-field/crop/extract `self->pov_probe` → submit once on first `verify`/`identify`).

---

## 10. Shared Calibration Cache Rollout (Stable Checkpoint `goodix-55a2-stable-2027-01-02`)

Before starting work on a unified Goodix touch matcher to supersede NBIS, the working `goodix55a2` enclave touch pipeline and the shared calibration cache rollout are checkpointed under annotated tag **`goodix-55a2-stable-2027-01-02`**.

### Shared API (`6e87f5b`)
- Added `GoodixTlsCalCacheParams`, `goodix_tls_image_baseline_looks_empty()`, and `goodix_tls_image_cal_cache_{load,save}()` in `libfprint/drivers/goodix-tls-image.{h,c}` (default magic `"GXTLSCL1"`, mode `0600`).
- Refactored `goodix55a2.c` to use the shared helper (preserving magic `"GX55A2CL"` and `min_empty_mean = 1900.0`, `max_empty_std = 210.0`).
- Fixed `goodix5125.c` to capture/cache a dedicated no-finger `ImageBase` during `dev_open()` instead of seeding `goodix_chicago_new_preprocessor()` from a finger-on `self->last_frame`.
- Added missing `openssl` helper entries for `goodix5125`, `goodix53xd`, and `goodix5f10` in `meson.build`.
- Added `/goodix-tls-image/cal-cache` unit test in `tests/test-goodix55a2.c`.

### Drivers Wired to Shared Cache (This Commit)
All four use default magic `"GXTLSCL1"` with `min_empty_mean = 0.0, max_empty_std = 0.0` until real empty-sensor statistics are measured on hardware:

| Driver | Dimensions | Cache Path | Additional Fixes |
|---|---|---|---|
| `goodix55x4.c` | `56×176` | `/var/lib/fprint/goodix55x4-calibration.bin` | Fixed `G_GSIZE_FORMAT` warning (`(gsize) self->rx_buffer->len`) |
| `goodix5f10.c` | `176×54` | `/var/lib/fprint/goodix5f10-calibration.bin` | **Fixed missing `fpi_ssm_next_state (ssm);` stall** in `SCAN_CALIBRATE_STASH` |
| `goodix511.c` | `88×80` | `/var/lib/fprint/goodix511-calibration.bin` | **Fixed missing `fpi_ssm_next_state (ssm);` stall** in `SCAN_CALIBRATE_STASH`; rebuilds `burst_ref_img` on cache hit |
| `goodix581a.c` | `80×64` | `/var/lib/fprint/goodix581a-calibration.bin` | Replaced `g_memdup2()` (`GLIB_VERSION_2_56` mismatch) with `g_malloc` + `memcpy` |

### Verification at Tag `goodix-55a2-stable-2027-01-02`
- `build-enclave-install` (`goodix55a2,goodix55x4`, `-Dgoodix55a2-matcher=enclave`): **`12/12` passed, `0` failed, `21` skipped**.
- `build-all-fix` (all Goodix drivers): **`18/18` passed, `0` failed, `21` skipped**.
- Installed `/usr/lib64/libfprint-2.so.2.0.0` matches `build-enclave-install`: `sha256: 22376a8199aeb3ee446f67d8a83b4dc8fdec5e0aac7f6ec39c955611f31e8245`.
- `fprintd.service`: unmasked and active.
