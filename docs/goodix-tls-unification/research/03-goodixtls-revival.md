# 03 — `goodixtls` revival assessment & characterization-test map

Date: 2026-12-31. Scope: decide whether the community unified Goodix TLS driver is
revivable against current libfprint, and map pure functions to golden
"same input → same output" tests for a possible consolidation.

Trees (read-only analysis; no modifications made to any of the three repos):

- PR target: `/tmp/opencode/community-pr` — libfprint **1.94.5**, branch
  `goodix55a2-standalone`, our driver `goodix55a2{,-image,-secrets,-psk-tool}.c`.
- Newer canonical: `/home/sugeethjsa/libfprint-v1.94.100` — **1.94.100** with the
  same goodix55a2 work committed on top (driver/test files byte-identical to the PR).
- Unified code under assessment:
  `/tmp/opencode/vyrm1n-55a2/libfprint/drivers/goodixtls/`
  (`goodix.c` 1706, `goodix55x4.c` 1465, `goodix511.c` 698, `goodix_proto.c` 140,
  `goodixtls.c` 201 lines + headers).

A throwaway copy was built under `/tmp/opencode/findings/gx-build/` (explicitly
allowed; the three real trees were never built/modified).

---

## 1. Executive verdict

**Revivable at the code level: YES, cheaply (S for "make it compile/link").**
The driver-facing libfprint API used by `goodixtls` is essentially unchanged from
the branch's base through 1.94.5 and 1.94.100. A syntax/object/link audit plus a
real throwaway Meson build shows the snapshot compiles and links against the PR
tree after deleting **one** fork-added line (`goodix55x4.c:1454`, the
`algorithm = FPI_DEVICE_ALGO_NBIS` assignment) and adding the Meson source entries.

**Revivable as a branch/merge: NOT recommended as a whole.** The org branch
(`goodix-fp-linux-dev/libfprint:goodixtls`, head `c343b69`, last commit 2023-07-23,
merge-base with master `89509c7` 2022-11-02, **168 ahead / 23 behind**) targets
1.94.5-development API and its profiles are old (`goodix5xx.c` 577 lines). The
vyrm1n snapshot is a 2026 squashed "vibe-coded" fork (its own README says so) that
has already retrofitted the 55x4 profile to the **55a2** sensor — including the
`27c6:55a2` USB ID, which collides with our validated standalone driver. Its image
pipeline is a partial back-port of our own work, while its TLS/PSK/cancel/LED/security
behavior is behind ours and contains real bugs. Only 55a2 hardware exists here, so
the 511/55b4/55a4 profiles cannot be hardware-validated.

**Effort:**

| Goal | Size | Notes |
|---|---|---|
| Make snapshot compile+link vs 1.94.5/1.94.100 | **S** (~0.5–1 day) | 1 source line + ~10 Meson lines + hwdb regen; proven by throwaway build |
| Merge-quality core port (strict checksums, TLS pump hardening, remove debug/PGM/env cruft, tests, ID policy) | **M** (~1–2 weeks) | Core ~2.5k LOC; profiles ~2.2k LOC |
| Hardware validation of the 55a2 profile | **M** | Possible here; must re-prove enroll/verify/cancel/LED/PSK/thermal |
| Hardware validation of 511 / 55x4 profiles | **L / blocked** | No such hardware; cannot claim revival for them |
| Rebase the entire 168-commit org branch forward | **L** | Mostly Meson/hwdb conflicts + importing unvalidated 2021-23 code; low value |

**Recommended strategy: option (c)** — keep our standalone `goodix55a2` as the
validated reference; treat `goodixtls` as a reference for the 511/55x4 command
tables, config blob and TLS flow; **extract a shared core only when a second device
actually lands**, using the golden vectors in §4 to prove behavior preservation.
Rationale in §3.4.

---

## 2. What API/version was `goodixtls` written against?

Two distinct layers must not be conflated:

1. **Original community branch (2021–2023).** Copyright headers name Alexander
   Meiler / Matthieu Charette (2021). The org branch root `meson.build` declares
   `version: '1.94.5'` (the development version after 1.94.4); the GitHub compare
   API gives merge-base `89509c7` (2022-11-02) and branch head date 2023-07-23.
   It was therefore written against **1.94.5-era master** (SSM v2, the
   `fpi_usb_transfer` API, `FpImageDeviceClass` with `bz3_threshold/img_width/...`,
   OpenSSL 1.x). Its Meson wiring is the old string-list driver dict
   (`libfprint/meson.build:142-159` in the org tree).

2. **The vyrm1n snapshot on disk is already a partial forward-port.** Its root
   `meson.build` says `1.94.6` (`meson_version >= 0.56.0`), it calls
   `fpi_device_class_auto_initialize_features()` (a newer helper), and its
   `fpi-image-device.h` carries a **fork-local hack** adding
   `FpiImageDeviceAlgorithm algorithm` (`fpi-image-device.h:74-78,116` in that tree)
   that exists in **no upstream release** (absent from both 1.94.5 and 1.94.100).
   That tree also contains a `sigfm/` directory and `fp_image_get_sigfm_info()`
   additions that 1.94.100 does not have — further evidence it is a divergent fork,
   not a pristine 1.94.6.

### Verification performed (reproducible)

- Extracted the exact compile flags from the PR's existing
  `build/compile_commands.json` and ran `gcc -fsyntax-only` (the PR flags include
  `-Werror=implicit*`) against each goodixtls `.c` using the PR headers, and again
  using the 1.94.100 `builddir/compile_commands.json` flags/headers.
  - Snapshot: `goodix_proto.c`, `goodixtls.c`, `goodix.c`, `goodix511.c` → **0
    errors**; `goodix55x4.c` → **2 errors, both from line 1454** (`algorithm` field
    missing / `FPI_DEVICE_ALGO_NBIS` undeclared).
  - Original org sources (downloaded from GitHub into
    `/tmp/opencode/findings/org-src`, include root `/tmp/opencode/findings/org-root`
    for their `drivers/goodixtls/...` includes): **all 5 files 0 errors** against
    PR headers.
- Compiled all five snapshot objects (with the `algorithm` line removed) using the
  PR flags, `ld -r` combined them, and checked undefined `fpi_*`/`fp_*` symbols
  against every object in the PR build: **no missing symbols** (the only initially
  "missing" `fpi_device_goodixtls_get_type` is the abstract parent type defined in
  `goodix.c` itself).
- **Throwaway Meson build** (`/tmp/opencode/findings/gx-build`, copy of the PR tree
  with `drivers/goodixtls/` added and one combined driver dict entry):
  `meson setup -Ddrivers=goodix55a2,goodixtls55x4 ...` succeeded;
  `ninja libfprint/libfprint-drivers.a` and `libfprint-2.so.2.0.0` **linked
  successfully** (warnings only; the PR does not use global `-Werror`). The
  `fprint-list-udev-hwdb` tool also built and ran.

**Conclusion:** the driver-facing C/ABI surface used by this code did not move
between 1.94.5-dev (2022) and 1.94.100. The drift is almost entirely (a) one
fork-local struct hack, (b) build-system/plumbing format changes, (c) generated
hwdb/test registration, and (d) runtime/security quality gaps — not renamed SSM/USB
APIs.

---

## 3. Concrete drift vs 1.94.5 / 1.94.100

### 3.1 Class fields and driver API the task flagged — actual status

| Item | goodixtls cite | Current equivalent / status |
|---|---|---|
| `bz3_threshold` | `goodix55x4.c:1453` (=24), `goodix511.c:687` (=24) | **Still present**: PR `libfprint/fpi-image-device.h:107`; 1.94.100 `:107`. Ours sets 26 at `goodix55a2.c:2197`. No change. |
| `algorithm` / `FPI_DEVICE_ALGO_NBIS` | `goodix55x4.c:1454` | **REMOVED/NEVER EXISTED upstream.** Not in PR or 1.94.100 `fpi-image-device.h`; no `FPI_DEVICE_ALGO_*` anywhere in 1.94.100. The field exists only in the fork's patched header (`vyrm1n .../fpi-image-device.h:74-78,116`). **This is the only hard source break.** Delete the line; NBIS is the implicit image matcher. Do not port the header hack. |
| `img_width` / `img_height` | `goodix55x4.c:1455-1456` (168 / 0), `goodix511.c:688-689` | Present: `fpi-image-device.h:108-109`. Ours `goodix55a2.c:2189-2190` (168 / -1). No change. |
| `temp_hot_seconds` / `temp_cold_seconds` | `goodix55x4.c:1447-1448` (1800 / 540) | Present: `fpi-device.h:157-158` (1.94.100 `:165-166`). Ours sets `temp_hot_seconds = -1` (`goodix55a2.c:2186`; `-1` ⇒ `FP_DEVICE_FEATURE_ALWAYS_ON` via `fpi-device.c:86-87`). No API change; policy differs. |
| `nr_enroll_stages` | `goodix55x4.c:1439` (6), `goodix511.c:681` (10) | Present: `fpi-device.h:153` (1.94.100 `:161`). Ours leaves the core default. No change. |
| `scan_type` | `goodix55x4.c:1440` `FP_SCAN_TYPE_SWIPE`; `goodix511.c:684` `..._PRESS` | Present: `fpi-device.h:154`. Ours SWIPE at `goodix55a2.c:2181`. No change. |
| `fpi_device_class_auto_initialize_features` | `goodix55x4.c:1464`, `goodix511.c:697` | Present: `fpi-device.h:178`, impl `fpi-device.c:61`. No change (ours simply doesn't call it). |
| SSM `fpi_ssm_new` / `_start` / `_next_state` / `_mark_failed` | throughout, e.g. `goodix55x4.c:1396`, `goodix.c:1561` | Identical: `fpi-ssm.h:62-72`. |
| `fpi_ssm_jump_to_state` | `goodix55x4.c:913,938,1083` | Present `fpi-ssm.h:77` (and `_delayed` `:81`). No change. |
| `fpi_ssm_start_subsm` | `goodix55x4.c:1207`, `goodix511.c:309` | **Still present and implemented**: `fpi-ssm.h:72`, `fpi-ssm.c:307` (some newer drivers avoid sub-SSMs, but it was not removed). |
| `fpi_ssm_set/get_data` | `goodix.c:1503,1424` | Present `fpi-ssm.h:90-93`. No change. |
| `fpi_usb_transfer_new/fill_bulk/fill_bulk_full/submit/submit_sync` | `goodix.c:492-526` | Signatures identical: `fpi-usb-transfer.h:108,115,120,146,152`. `submit` still takes `(timeout_ms, GCancellable*, cb, ud)` — the cancellation parameter was **not** removed. |
| `fpi_device_get_usb_device` | `goodix.c:1322,1366`; `goodix55x4.c:332` | Present: PR `fpi-device.h:220`; 1.94.100 `:228`. |
| `g_usb_device_claim/release_interface(dev, iface, flags, err)` | `goodix.c:1322-1323,1366-1367`; `goodix55x4.c:334,339` | Matches system gusb 4-arg `GUsbDeviceClaimInterfaceFlags` API. Meson's `gusb >= 0.2.0` floor (`meson.build:85`) is stale vs the flags arg but is not a build break on current systems. |
| `fpi_device_add_timeout(dev, ms, fn, ud, destroy)` | `goodix55x4.c:1416`; `goodix.c:582` | Present with same 5-arg shape: `fpi-device.h:257`. |
| `fpi_device_error_new(FP_DEVICE_ERROR_GENERAL)` | `goodix55x4.c:964,1043` | Present `fpi-device.h:231`. |
| `fpi_image_device_image_captured / report_finger_status / session_error / activate_complete / ...` | `goodix55x4.c:906,937,1082,...` | Same signatures in `fpi-image-device.h:126-145`. |
| `FPI_IMAGE_COLORS_INVERTED` | `goodix55x4.c:925,1068` | Present `fpi-image.h:38` (1.94.100 `:40`). |
| `fpi_assemble_frames`, `struct fpi_frame_asmbl_ctx`, `fpi_frame.delta_x/y` | `goodix55x4.c:795-800,923,1066` | Identical `fpi-assembling.h:36-69` (byte-identical header between trees). |
| `G_DEBUG_HERE()` | `goodix55x4.c:1403`, `goodix511.c:642` | Not a libfprint macro — provided by GLib (`gmessages.h:281`). Fine. |
| `G_DECLARE_DERIVABLE_TYPE(..., FPI, DEVICE_GOODIXTLS, FpImageDevice)` | `goodix.h:27-28`; finals `goodix55x4.c:127`, `goodix511.c:67` | Still works; the 4th macro arg only forms the type symbol. Meson's type registration emits `fpi_device_<driver>_get_type` (`libfprint/meson.build:204-210`), so the Meson driver name must be `goodixtls55x4` to match `fpi_device_goodixtls55x4_get_type` (`goodix55x4.c:130`). |
| OpenSSL init/deprecated calls | `goodixtls.c:93` (`SSL_CTX_set_ecdh_auto`), `:169-171` (`SSL_load_error_strings/OpenSSL_add_ssl_algorithms/SSL_library_init`) | Compile clean against the system's OpenSSL 4.0 headers (compatibility macros; deprecation warnings only). Current Meson requires **openssl >= 3.0** (`meson.build:226`; 1.94.100 `:241`); the org Meson used an unversioned `dependency('openssl')`. |

Header drift PR→1.94.100 is immaterial for this code: `fpi-ssm.h`,
`fpi-usb-transfer.h`, `fpi-image-device.h`, `fpi-assembling.h` are byte-identical;
`fpi-device.h` only adds an emulation helper declaration; `fpi-image.h` changes an
internal struct field; `fpi-log.h` adds hex-dump helpers.

### 3.2 Build-system / packaging drift (the real porting work)

1. **Driver source dict format changed.**
   - PR 1.94.5: `driver_sources = { 'name': [ 'strings.c', ... ] }`
     (`libfprint/meson.build:83`; goodix55a2 entry `:142-145`); `helper_sources`
     at `:147` (`'openssl': []` at `:162`).
   - 1.94.100: same dict but values are `files(...)` objects
     (`libfprint/meson.build:84-151`; goodix55a2 `:137-141`); `helper_sources`
     `:153`.
   - Org goodixtls pattern (cleaner than the snapshot's): profile in
     `driver_sources` (`goodix511` at org `libfprint/meson.build:142-143`), core in
     `helper_sources['goodixtls']` (`:154-159`: proto+goodix+goodixtls+5xx), root
     `driver_helper_mapping` `'goodixtls511': ['goodixtls']` (org root
     `meson.build:162`), and a helper dep block adding **openssl**
     (org root `meson.build:218-223`). The snapshot instead added a redundant
     second source-append loop (`vyrm1n libfprint/meson.build:268-272`) and a
     `goodixtls` helper that requires **openssl + threads**
     (`vyrm1n meson.build:167,229-238`).
   - Minimal proven entry used in the throwaway build (PR format): one
     `driver_sources['goodixtls55x4']` list containing `goodix55x4.c`,
     `goodix_proto.c`, `goodix.c`, `goodixtls.c`; openssl is already pulled by the
     goodix55a2 helper when both drivers are selected. For a standalone goodixtls
     selection, map the profile to the existing `'openssl'` helper and add a
     `threads` dependency for `goodixtls.c`'s `pthread_create` (`goodixtls.c:198`).

2. **Driver selection metadata changed in 1.94.100.** PR uses an explicit
   `default_drivers = [ ... ]` list (`meson.build:102-133`, goodix55a2 at `:126`)
   plus `driver_helper_mapping` (`:151-166`). 1.94.100 replaces this with a
   `drivers_info = { name: { 'helper': [...], 'optional': ..., ... } }` dict
   (`meson.build:118-156`, goodix55a2 at `:144`) from which default/virtual lists
   are derived (`:161-172`). A forward port must add the profile there.

3. **USB-ID collision (must be a design decision, not a build issue).**
   - Snapshot 55x4 id table: `27c6:55b4, 55a4, 55a2` (`goodix55x4.h:75-80`).
   - Our driver owns `27c6:55a2` (`goodix55a2.c:2130-2133`).
   - Runtime selection is first-wins on equal score: `fp-context.c:214-245`
     initializes `found_score = 0`, default score `50`, and skips any driver with
     `driver_score <= found_score`. Registration order is the Meson driver-list
     order, so whichever is listed first binds the device.
   - The hwdb generator **dedupes** the shared ID first-wins: in the throwaway
     build, `fprint-list-udev-hwdb` emitted `55A2` only under the `goodix55a2`
     section and `55B4/55A4` under `goodixtls55x4`. Do not rely on the generated
     hwdb to resolve the runtime collision. Options: drop `55a2` from the goodixtls
     table (keep 55b4/55a4), or give one driver a `usb_discover` score.
   - Note: `27c6:5110` (goodixtls511, `goodix511.h:61-64`) is not claimed by any
     current driver source; the stale `5110/5117` lines in the PR's
     `data/autosuspend.hwdb:351-352` are leftover generated content.

4. **hwdb regeneration is enforced by a test.** The `udev-hwdb` test
   (`tests/meson.build:~216-224`, `tests/test-generated-hwdb.sh`) diffs
   `data/autosuspend.hwdb` against the generator output when default drivers are
   enabled; adding 55b4/55a4 (and deciding 5110) requires
   `ninja -C <build> sync-udev-hwdb` (`libfprint/meson.build:339`).

5. **Unit-test wiring.** PR `tests/meson.build:151-156` lists `goodix55a2` in
   `unit_tests`, and `:198-201` compiles `goodix55a2-image.c` +
   `goodix55a2-secrets.c` directly into the test binary; 1.94.100 equivalent at
   `tests/meson.build:311-316,357-360`. There are **no** goodixtls tests. A
   goodixtls characterization suite needs the same treatment (and a decision on
   static-function access, §4.0).

### 3.3 Code-level issues that compile but block an upstream-quality revival

These matter for effort estimation and for what consolidation must fix; they are
not API drift:

- `goodixtls.c:41-53` `err_from_ssl()` allocates a `GError` with raw `malloc`,
  sets `code` to an OpenSSL error code and does `malloc(strlen(msg)); strcpy`
  (off-by-one heap overflow; no GError domain). Callers then `g_error_free` it
  indirectly — incompatible with GLib GError semantics.
- `goodix.c:1666-1679` image handler: `const guint16 size = -1;` (65535),
  `malloc(size)`, a **single** `goodix_tls_server_receive()`/`SSL_read`, no
  `SSL_ERROR_WANT_READ`/partial-record loop, then `free(buff)` while the callback
  receives `buff` (use-after-free risk depending on callback). Our driver loops
  `SSL_read` until `PLAINTEXT_SIZE` (`goodix55a2.c:695-718`).
- TLS architecture uses a `socketpair` + `pthread` accept thread
  (`goodixtls.c:175-198`) and blocking `SSL_read` on the USB callback thread;
  libfprint's model is one SSM thread. Our memory-BIO pump
  (`goodix55a2.c:549-650`) is the safer pattern and removes the pthread dep.
- Checksum results are computed but **ignored**: `goodix_receive_protocol`
  `// TODO implement checksum` (`goodix.c:338,340-341`); `goodix_receive_pack`
  likewise (`:383,389-390`). Our parsers enforce both header and inner checksums.
- Hardcoded zero PSK in the TLS callback (`goodixtls.c:69-76` ignores identity and
  any key file); the profile compares the device hash to a hardcoded constant
  (`goodix55x4.c:244`). No fail-closed key selection, no consent-gated write.
- Debug cruft: `g_print` in the PSK parser (`goodix.c:211,217`), PGM writers
  (`goodix55x4.c:1086-1112`), `GOODIX_SAVE_DIR` / `GOODIX_SWIPE_FDT` env knobs
  (`:903,928,1072`), `TODO remove every GDestroyNotify` (`goodix.c:66`).
- Dead/suspect code: `rotate_frame()` (`goodix55x4.c:552-561`) is never called and
  its `buff[x*WIDTH+y]` indexing aliases/collides for the 56×176 geometry;
  `process_frame`/`save_frame` (`:634,644`) are unused by the active swipe path.
- `goodix_proto.c:105,131` uses `g_memdup` (deprecated in newer GLib but still
  available; the build pins `GLIB_VERSION_MAX_ALLOWED=2.56`, hiding deprecations).

### 3.4 Architecture comparison and recommendation

**Overlap (same protocol family, independently re-derived):**

- **Outer pack/checksum**: 4-byte header `flags, len16, sum8(first 3)` + 64-byte
  endpoint padding; identical to our `goodix55a2_build_command`
  (`goodix55a2-image.c:87-119`).
- **Inner proto/checksum**: `cmd, len16(=payload+1), payload, 0xaa-sum`; identical
  to `goodix55a2-image.c:99-106`. Proven byte-equivalent on the existing vector
  (cmd `0xa8`, payload `00 00` ⇒ `a0 06 00 a6 a8 03 00 00 00 ff` + zero pad).
- **Decode layering**: goodixtls `0xb2` handling strips 9 bytes from the decoded
  pack payload (`goodix.c:414-415`); our image header is 13 bytes from the
  container start = 4 outer + 9 inner (`goodix55a2-image.c:24,270-289`). Same 9-byte
  sub-header.
- **12-bit unpack**: the 6-byte→4-pixel nibble math is character-for-character the
  same (`goodix55x4.c:533-539` vs `goodix55a2-image.c:295-298`).
- **TLS-PSK role**: both are OpenSSL TLS1.2 PSK *servers* with a PSK callback.
- **PSK identity/hash**: the 32-byte reference hash is identical
  (`goodix55x4.h:37-41` == `goodix55a2-secrets.c:24-29`), and the TLV is
  `00 07 00 02 bb 20 00 00 00` + 32 hash in both
  (`goodix55x4.c:230` compares u32 `0xbb020007`; ours `goodix55a2-secrets.c:153-155`).
- **Swipe geometry endpoint**: both produce **168×48** stripes and stack them with a
  fixed **48-row** step, no cross-correlation (`goodix55x4.c:1061-1066`;
  `goodix55a2-image.c:631-637`).
- **MAD motion gate**: same mean-absolute-difference formula and the same threshold
  **22** (`goodix55x4.c:781-787,83` vs `goodix55a2-image.c:593-604`,
  `goodix55a2.h:45`).

**Material differences (why a wholesale merge would regress the 55a2):**

| Aspect | goodixtls 55x4 (snapshot) | Our goodix55a2 |
|---|---|---|
| TLS transport | socketpair + pthread + blocking `SSL_read` once (`goodixtls.c`, `goodix.c:1649-1681`) | Memory BIO, SSM-driven WANT_READ loop, exact-length decrypt (`goodix55a2.c:549-740`) |
| Command exchange | single global cmd/ack/reply state + accumulating buffer (`goodix.c:330-454`) | Per-exchange rx buffer + reply array + `reply_count`, bounded length, stray-byte handling (`goodix55a2.c:280-380`) |
| Checksum enforcement | computed, ignored (TODOs) | strict, with `FP_DEVICE_ERROR_PROTO` |
| Frame geometry | raw 56×176 portrait; crop 4; explicit transpose in `swipe_make_stripe` (`:718-726,824-829`) | raw 176×54; asymmetric crop x4/y3; direct 168×48 (`goodix55a2-image.c:545-556`) |
| Image correction | single empty-frame abs-diff background (`postprocess_frame:607`), 4-channel FPN equalization + p10/p90 (`:732-778`), per-stripe p5/p95 (`:803-831`) | 13-frame median baseline + 3-frame stability (`:360-430`), Q13 flat-field (`:433-446`), 1/99 percentile normalize (`:449-519`), per-stripe p5/p95 contrast (`:559-590`) |
| Frame gating | raw-mean finger detect + upper-envelope EMA (`:943-961`), static/motion state machine (`:986-1035`), autocorrelation validity gate (`:661-705`), optional FDT mode | MAD distinct-frame selection only (`append_swipe_frame:1612-1638`); calibration stability gates earlier |
| Cancel / deactivate | deactivate schedules sleep after 250 ms (`:1414-1417`); cancellable token only torn down at `img_close` (`goodix.c:1350-1368`); `goodix_cancel_receive` exists but unused by profile | explicit deactivating flag, delayed-SSM cancel + mark-completed, drain-to-frame-boundary, LED restore, `dev_cancel` routes through `fpi_image_device_deactivate` to avoid endpoint-residue wedge (`goodix55a2.c:2046-2096`) |
| LED | re-send `SetLed(0x00)` every waiting frame; comment says payload has no visible effect (`:967-973`) | firmware one-shot triple-blink-then-solid pattern + throttled state machine + guaranteed clear (`goodix55a2.c:188-192,1709,1953-1971`) |
| PSK | hardcoded zero key; hardcoded expected hash; read-only check in active flow | key file (PSK+hash), zero-PSK fallback, fail-closed mismatch handling, one-shot admin consent token for reset, standalone C provisioning tool (`goodix55a2-secrets.c`, `goodix55a2-psk-tool.c`, `goodix55a2-psk-provision.h`) |
| Enroll stages / thermal | 6 stages, 30-min hot model (`:1439,1447`) | core default stages; thermal model disabled (-1) with rationale (`:2182-2186`) |
| Tests | none | 12 gtest cases + env-gated real fixture (`tests/test-goodix55a2.c`) |

**Recommendation: (c) reference-only, keep our driver, extract a shared core after a
second device.**

- (a) Rebase the whole branch: the API rebase itself is small, but it imports 168
  commits of 2021-23 profile code plus the fork's 2026 retrofits, debug/PGM/env
  cruft, the 55a2 ID collision, and security regressions — and the 511/55x4
  profiles cannot be tested on the only hardware present. It would replace a
  validated, tested 55a2 driver with an unvalidated hybrid.
- (b) Cherry-pick core now and re-implement profiles: the core is already
  re-implemented in our tree in a cleaner, tested form; re-implementing 511/55x4
  without hardware is speculative and would still need the same validation later.
- (c) When a 511/55b4/55a4 device materializes: extract the proven common subset
  (outer/inner pack+checksum, container parse, 12-bit unpack group, MAD, TLV/hash,
  possibly the BIO TLS pump) into `goodix-tls-core.c`, seed it with the golden
  vectors below, and add the second profile against captured fixtures. The
  goodixtls tree remains the command-table/config-blob reference (e.g. the exact
  Windows config at `goodix55x4.h:50-73`, OTP/register commands in `goodix511.c`).

---

## 4. Characterization / golden-test map

### 4.0 Test mechanics note

`tests/meson.build:198-201` compiles `goodix55a2-image.c` and
`goodix55a2-secrets.c` directly into `test-goodix55a2`, but the test only includes
`goodix55a2.h`, so **static** helpers (`sum8`, `unpack_group`,
`percentile_from_histogram`, ...) are currently exercised indirectly. To pin them
directly, either `#include "../libfprint/drivers/goodix55a2-image.c"` from the test
(and stop compiling the `.c` separately), de-static + declare in a private header,
or — preferred during consolidation — move pure math into a small
`goodix55a2-math.c`/future `goodix-tls-core.c`. The goodixtls image helpers are all
`static`; the same three options apply, with the include-the-.c trick being fastest
for a one-off characterization harness (the file already compiles with the
libfprint private dependency).

### 4.1 Our `goodix55a2` functions — candidates and vectors

File: `libfprint/drivers/goodix55a2-image.c` unless noted. "Covered" refers to
`tests/test-goodix55a2.c`.

| # | Function (line) | Does | Vectors to pin (input → output) | Status |
|---|---|---|---|---|
| O1 | `select_bulk_endpoints` (`:27`) | picks unique bulk IN/OUT from descriptor addresses | `{0x01,0x82}`→in 0x82/out 0x01; reversed `{0x84,0x03}`; ambiguous `{0x01,0x02,0x82}`→NOT_SUPPORTED; add: endpoint 0x00 rejected, missing direction | Covered (`:59`) + add edge cases |
| O2 | `sum8` (static `:65`) | mod-256 byte sum | empty→0; `{a0,06,00}`→a6; `{ff,02}`→01; 256-byte wrap | Indirect only |
| O3 | `pad64` (static `:77`) | zero-pad to 64 | len 10→64; 64→64; 65→128; bytes beyond old len are 0 | Indirect (packet len==64 asserted) |
| O4 | `build_command` (`:87`) | outer+inner packet, both checksums, 64-pad | cmd a8 payload `00 00` → exact `a0 06 00 a6 a8 03 00 00 00 ff` then zeros; add empty payload; payload len 255/256 boundary; cmd e4; **cross-check byte equality with goodixtls `encode_pack(encode_protocol())`** | Covered (`:87`) one vector; add boundaries + cross-impl |
| O5 | `build_tls` (`:122`) | 0xb0 container + checksum + pad | empty payload; known 16-byte TLS record; verify `len16`, header cksum, padding | **Not covered** |
| O6 | `validate_container` (`:145`) | type/header-cksum/exact-length gate | truncated <4; wrong type; bad header cksum; `length+4 != total`; valid 0xa0/0xb0/0xb2 | Partial via parser tests; add direct table |
| O7 | `parse_command_reply` (`:181`) | validates outer+inner, returns payload slice | firmware vector (`:105-109`) → 23-byte string; checksum tamper→PROTO; add wrong expected cmd; inner len mismatch; truncated; payload pointer/len exactness | Covered (`:103`) happy+tamper; add negatives |
| O8 | `parse_command_ack` (`:229`) | ACK cmd + status bit0 | established/pre-TLS/invalid ACKs (`:149-157`); add payload_len 1; bit0 clear; wrong acked cmd | Covered (`:147`) |
| O9 | `parse_tls_reply` (`:254`) | 0xb0 container → payload after 4 | known 0xb0 record; wrong type; length mismatch | **Not covered** |
| O10 | `parse_image_reply` (`:270`) | 0xb2 + 13-byte header → image payload | vector `b2 0c 00 be 00 20 0a 00 00 00 00 00 00 aa bb cc` → 3 bytes; add total==13 boundary (error), 14 bytes→1 payload, bad header cksum | Happy path in `:103`; add boundary |
| O11 | `unpack_group` (static `:292`) | 6 packed bytes → 4×12-bit pixels | explicit group e.g. packed `{p0hi_nib...,}` with known pixels `{0x123,0x456,0x789,0xabc}` → exact bytes; inverse of test `pack_group` (`:21-36`) | Indirect via full-frame test |
| O12 | `unpack_frame` (`:302`) | 176×84 wire rows → 176×54 u16 image (transposed indexing) | synthetic row-major pattern round-trip (`:174-212`); trailing pad bytes `a5/5a` ignored; wrong total size→PROTO; real `frame_390` fixture with two spot values (`:353-394`) | Covered incl. env-gated real fixture |
| O13 | `build_calibration` (`:360`) | per-pixel median of odd frame count | 5-frame offsets `{-5,0,4,1,40}` → median `2801+col` (`:309-350`); add 0 frames/even count→DATA_INVALID; known 3-frame median | Covered |
| O14 | `calibration_is_stable` (`:388`) | median per-frame mean abs deviation vs baseline | close offsets pass; ±30 drift fails (`:274-306`); add deviation exactly at threshold; frame-count mismatch; interior-pixel-only indexing | Covered |
| O15 | `flat_field` (`:433`) | `(baseline-raw)*Q13/kr`, clamp 4095 | constant case →51 (`:336-342`); add kr=0/NULL→Q13; raw>baseline→0; kr=2×Q13 halves; rounding | One vector only |
| O16 | `percentile_from_histogram` (static `:449`) | interpolated rank percentile | known histogram (e.g. mass at 100/200) → p1/p99 values; rank interpolation; empty histogram behavior | Indirect via normalize |
| O17 | `normalize` (`:476`) | 1/99 percentile stretch to u8 | monotonic interior → corners 0/255 (`:397-415`); add all-zero frame → all-zero output; constant frame (hi<=lo) → zero; known two-level frame → exact mapped levels | Covered partially |
| O18 | `finger_metrics` (`:522`) | mean + fraction >24 | all-zero→(0,0); known constant c→(c, c>24?1:0); mixed threshold boundary | **Not covered** |
| O19 | `crop_stripe` (`:545`) | 176×54 → 168×48 at offset (4,3) | gradient pattern checks first pixels (`:224-234`); add full-coordinate mapping `out[y,x]=full[(y+3)*176+(x+4)]`; edge exclusion proof | Covered partially |
| O20 | `stripe_contrast` (`:559`) | in-place p5/p95 stretch | currently smoke-only (`:237`). PIN: constant buffer → defined output (hi=lo+1 guard); two-level buffer → 0/255; crafted histogram where cumulative crosses 5%/95% at known bins; output always 0..255 | Smoke only — **needs exact vectors** |
| O21 | `stripe_mad` (`:593`) | mean per-pixel abs diff over 8064 px | identical→0; constant 100 vs 200→100 (`:240-244`); add single-pixel delta d → floor(d/8064); known checkerboard; NULL→0 | Covered for 2 cases |
| O22 | `assemble_swipe` (`:616`) | sets fixed deltas then `fpi_assemble_frames` | 13 stripes → height 48*13, width 168, `delta_y=48*i`, `delta_x=0` (`:246-271`); add pixel placement (stripe i content appears at rows 48i..); NULL frames→NULL | Covered geometry; add content placement |
| O23 | `zero_psk_hash` (`secrets.c:32`) | fixed 32-byte constant | pin exact bytes `81 b8 ff 49 ... 03 61` (same as goodix55x4.h) | Used but not explicitly asserted — add golden array |
| O24 | `parse_hex_line` (static `secrets.c:39`) | 64 hex chars →32 bytes | uppercase/lowercase; CRLF; spaces; odd digits; 65 bytes; non-hex; empty | Indirect via load test |
| O25 | `psk_load_file` (`secrets.c:61`) | two-line PSK+hash file | valid 64+64 lines (`:438-469`); one line→error; add CRLF, trailing spaces, third line, short hash | Covered happy/malformed |
| O26 | `psk_select` (`secrets.c:102`) | file-or-zero policy | missing default→zero PSK+zero hash, custom=FALSE; explicit missing→error; valid→custom=TRUE (`:419-500`); add unreadable file, bad hash line | Covered |
| O27 | `check_pmk_hash` (`secrets.c:147`) | exact 41-byte TLV prefix + hash compare | match; flipped hash byte→FALSE no error; truncated→PROTO (`:502-533`); add each prefix byte mutation; extra trailing bytes; wrong TLV length byte | Covered |
| O28 | `reset_request_present/consume` (`secrets.c:173,193`) | magic-token file + one-shot unlink | absent; wrong magic; empty; >4096; valid token→TRUE then file gone | **Not covered** (fixed path; needs path-injection refactor or root test) |
| O29 | `build_nop_preamble` (`goodix55a2.c:769`) | fixed 64-byte NOP with 0x88 null checksum | pin full 64 bytes (prefix `a0 08 00 a8 00 05 00 ... 88` at byte 11) | **Not covered** (static in driver .c) |
| O30 | `config_entry` / `config_fix_checksum` (`goodix55a2.c:~793,814`) | walk config sections; fix trailing u16 checksum with seed 0xa5a5 | known config blob → corrected last-two-bytes such that u16 sum relation holds; section out-of-range → -1 | **Not covered** |
| O31 | `append_swipe_frame` policy (`goodix55a2.c:1612`) | crop+contrast+MAD keep/drop (threshold 22, first always kept) | first frame kept; near-duplicate (MAD<22) dropped; distinct kept; `last_stripe` update only on keep | **Not covered** — extract pure `should_keep(last,new,have)` for a table test |
| O32 | PSK-tool pure helpers (`goodix55a2-psk-tool.c`): `sum8:107`, `hex_nibble:116`, `hex_decode:128`, `pack:152`, `proto:168`, `unproto_packet:269`, `read_tlv:483`, `read_hash:527`, `parse_psk_file:571` | libusb-free wire/TLV helpers in the standalone tool | same command vector as O4 (tool `pack/proto` bytes must equal driver bytes); TLV fixture O27; hex decode vectors; `unproto_packet` on the O7 reply | **Not in unit tests** (tool is a separate executable); compile these into the test or extract a tiny `psk-wire.c` |

### 4.2 `goodixtls` functions — candidates and vectors

`goodix_proto.c` (exported, easiest to test; no device dependency):

| # | Function (line) | Does | Vectors to pin |
|---|---|---|---|
| G1 | `goodix_calc_checksum` (`:27`) | guint8 rolling sum over guint16 length | same as O2; add length>255 truncation behavior |
| G2 | `goodix_encode_pack` (`:38`) | outer header+checksum, optional 64-pad | flags a0 + inner 6 bytes → `a0 06 00 a6 ...`; `pad_data=FALSE` exact length; `pad_data=TRUE` rounds to 64; payload_len 0 |
| G3 | `goodix_encode_protocol` (`:60`) | inner cmd/len/payload + `0xaa-sum` or `0x88` null checksum | cmd a8 payload 00 00 → `a8 03 00 00 00 ff`; `calc_checksum=FALSE` → last byte `0x88`; length field = plen+1; padding flag behavior |
| G4 | `goodix_decode_pack` (`:89`) | parse outer, g_memdup payload, checksum flag | round-trip G2; truncated (<4); declared length beyond buffer; bad checksum sets `*valid_checksum=FALSE` but still returns TRUE (pin this permissive behavior before tightening) |
| G5 | `goodix_decode_protocol` (`:114`) | parse inner; checksum + null-checksum flags | round-trip G3; the O7 firmware vector → cmd a8, 23-byte payload, valid cksum; **length field 0 underflow** (`le16-1` wraps → huge length; candidate crash/over-read vector to characterize current behavior); `0x88` accepted as null checksum |

`goodix.c` core (stateful; split pure parsing from device state where possible):

| # | Function (line) | Does | Vectors |
|---|---|---|---|
| G6 | `data_to_str` (`:70`) | bytes→lowercase hex | `{0xde,0xad}`→`"dead"`; empty→`""` |
| G7 | `goodix_receive_pack` (`:375`) + `goodix_receive_protocol` (`:330`) | accumulates chunks, dispatches 0xa0/0xb0/0xb2; 0xb2 strips 9 | feed the O7/O8/O10 vectors in 1-byte, 3-byte and whole chunks; pin callback payloads; 0xb2 payload equals our image bytes after the 9-byte sub-header; unknown flag; cmd mismatch; incomplete packet leaves buffered data |
| G8 | `goodix_receive_preset_psk_read` (`:174`) | parses PSK-read reply (status + TLV + hash) | the 41-byte fixture `00 07 00 02 bb 20 00 00 00`+32 hash → `flags=0xbb020007`, hash pointer at offset 9, len 32; pin the quirky `length-9` total-length check (`:216`) and `data+sizeof(GoodixPresetPsk)-3` offset (`:226`); malformed: short, bad status, bad flags, bad length |
| G9 | `goodix_send_data` chunking (`:512-540`) | splits output into 0x40-byte bulk writes | not pure (USB); characterize via a fake transfer or defer to integration |

`goodix55x4.c` image pipeline (all `static`; include-the-.c or extract):

| # | Function (line) | Does | Vectors |
|---|---|---|---|
| G10 | `decode_frame` (`:528`) | 6-byte groups → 12-bit pixels into 56×176, then crop-copy to 56×176 frame | one known group → same 4 pixels as O11; synthetic index pattern over all groups; raw size `176*56/4*6 = 14784` (`:55-56`); pin orientation vs our O12 (different geometry — do not assume same coordinate mapping) |
| G11 | `squash` (`:526`), `squash_frame` (`:562`), `squash_frame_linear` (`:576`) | 12→8 bit; linear min/max stretch | constant frame → 0 (special case); known min/max → endpoints 0/255; monotonicity; compare linear vs `/16` on a known frame |
| G12 | `postprocess_frame` (`:607`) | abs-diff against background | frame==bg → all 0, returns FALSE; frame>bg → difference; bg>frame → bg-frame; mixed sum → TRUE |
| G13 | `frame_ridge_validity` (`:661`) | max normalized autocorrelation shift 4..15 rows/cols | constant image → 0 (variance guard); synthetic periodic stripes at period p → high at shift p; white-noise seed → low; pin the 0.40 gate (`:657`) decisions |
| G14 | `swipe_raw_mean` (`:710`) | mean of 12-bit frame | constant c → c; known pattern mean |
| G15 | `swipe_build_out` (`:718`) | crop 4 each edge + `>>4` into 48×168 | known 56×176 frame → exact 48×168 bytes; clamp at 255; pin orientation (portrait) |
| G16 | `swipe_fpn_stretch` (`:732`) | equalize 4 row-interleaved channels to global mean, then p10/p90 stretch | uniform image unchanged; add known per-channel offsets → corrected means equal; two-level histogram → mapped endpoints; in-place clamp |
| G17 | `swipe_out_diff` (`:781`) | MAD over 48×168 = 8064 bytes | **same formula/count as O21 — feed identical buffers and require identical result**; 0 and constant-shift cases |
| G18 | `swipe_make_stripe` (`:803`) | transpose 48×168 out → 168×48 stripe + p5/p95 stretch | known `out` pattern → exact stripe coordinates (`stripe[x,y]=out[y*48+x]` pre-stretch); percentile bins; output dims 168×48 |
| G19 | edge-stack loop (`:1061-1066`) | `delta_y = 48*i` | same as O22 C9; pin via extracted helper or frame list inspection |
| G20 | `swipe_reset` (`:833`) | frees strips and resets state fields | after reset: strips NULL, counters/flags zero |
| G21 | (dead) `rotate_frame` (`:552`) | intended transpose; never called; aliasing indexing | characterize current output only if planning to fix/remove; golden vector documents the bug |

`goodix511.c`:

| # | Function (line) | Does | Vectors |
|---|---|---|---|
| G22 | `decode_frame` (`:411`) | same nibble math but starts at byte 8 and ends `RAW-5` | known frame with 8-byte prefix/5-byte suffix; group vectors shared with O11/G10; geometry from `goodix511.h` |
| G23 | `squash_frame_linear` (`:441`) | min/max stretch | same vectors as G11 |

`goodixtls.c`:

| # | Function (line) | Does | Vectors |
|---|---|---|---|
| G24 | `tls_server_psk_server_callback` (`:56`) | returns 32 zero bytes regardless of identity | `max_psk_len>=32` → length 32 and all-zero; `<32` → 0; pin before replacing with key-file callback |

### 4.3 Cross-implementation equivalence vectors (highest value for consolidation)

These directly answer "same input → same output" across the two codebases and should
become the shared-core test suite:

- **X1 checksum**: `{a0,06,00}→a6`; inner `{a8,03,00,00,00}→ff` (O2/G1).
- **X2 command packet**: `build_command(0xa8,[00,00])` ==
  `encode_pack(0xa0, encode_protocol(0xa8,[00,00], cksum=TRUE, pad=FALSE), pad=TRUE)`
  byte-for-byte including 64-byte padding (O4/G2/G3).
- **X3 reply decode**: the `test_reply_parser` firmware bytes decode under both
  `parse_command_reply` and `decode_pack+decode_protocol` to cmd `0xa8`, 23-byte
  payload, valid checksum (O7/G4/G5).
- **X4 ACK**: the three ACK fixtures (`test-goodix55a2.c:149-157`) under both
  parsers (O8/G5).
- **X5 image sub-header offset**: 0xb2 fixture ⇒ our payload at +13 absolute ==
  goodixtls payload at +9 relative to decoded pack payload (O10/G7).
- **X6 PSK TLV/hash**: 41-byte fixture accepted by both `check_pmk_hash` and
  `goodix_receive_preset_psk_read`; identical 32-byte constant (O23/O27/G8).
- **X7 MAD**: identical 8064-byte buffers ⇒ `stripe_mad` == `swipe_out_diff`
  (O21/G17), including the shared threshold 22.
- **X8 12-bit group unpack**: shared 6-byte group ⇒ identical 4 pixels
  (O11/G10/G22).
- **X9 stack deltas**: both assign `delta_y = 48*i`, `delta_x = 0` (O22/G19).
- **X10 PSK-tool wire functions** vs driver builders (O32/O4/O7).

### 4.4 Vectors that must be captured (not currently in the repo)

Existing in-repo vectors are synthetic plus one env-gated real fixture
(`GOODIX55A2_FIXTURE_DIR`, `frame_390.packed.bin` / `.native_u16le.bin`; the
directory is not in git). Needed for a defensible consolidation:

1. **55a2 command transcript**: one complete open sequence — NOP preamble, firmware
   version reply, PSK-read request/reply (real 41-byte TLV), config upload
   (`0x90`) + checksum, TLS handshake records, one `0x20` capture with ACK + 0xb2
   image records — as hex fixtures or a redacted pcap. The tree comment references
   `usb-mitschnitt.pcapng` (`goodix55x4.h:44-48`) but it is **not** in the repo;
   `/tmp/opencode/findings/raw/ext/tlambertz_single-scan.pcapng` and the
   `goodix-fp-dump` research JSON may supply related captures.
2. **Calibration set**: the real 13 calibration frames + the device `kr` Q13 array
   (or a representative dump) to pin `build_calibration`/`flat_field`/`normalize`
   on real sensor data; synthetic vectors only prove arithmetic.
3. **Packed frames**: 2–3 real `frame_*.packed.bin` + native pairs (the existing
   `frame_390` harness already defines the format and spot values at
   `test-goodix55a2.c:392-393`).
4. **TLS vectors**: a handshake transcript and one encrypted image record with the
   zero PSK, to pin the BIO pump and cipher (`PSK-AES128-CBC-SHA256` vs the
   goodixtls broad `PSK:@SECLEVEL=0` list) — cipher negotiation is currently
   untested.
5. **55x4/511 vectors (blocked)**: no hardware and no goodixtls-specific captures
   were found in the snapshot tree (only other drivers' pcaps under `tests/`).
   Before extracting the core for those profiles, capture at minimum: one
   `decode_frame` raw buffer (14784 bytes for 55x4), one PSK-read reply, and one
   assembled swipe. Until then G10–G23 are characterized only with synthetic data.
6. **Stateful sequences** (cancel-mid-capture, deactivate/reopen, LED command
   order) are not pure-function vectors; record expected SSM/USB command sequences
   for a future fake-device harness (the tree already has `test-device-fake.c`).

---

## 5. Appendix — verification artifacts

- Throwaway build copy (with the one-line hack removed and a combined Meson entry):
  `/tmp/opencode/findings/gx-build/` — configured with
  `-Ddrivers=goodix55a2,goodixtls55x4 -Ddoc=false -Dintrospection=false
  -Dudev_hwdb=disabled -Dudev_rules=disabled`; `libfprint-drivers.a` and
  `libfprint-2.so.2.0.0` link; `fprint-list-udev-hwdb` runs and emits 55A2 once
  (first-wins) plus 55B4/55A4.
- Org-branch sources downloaded for comparison: `/tmp/opencode/findings/org-src/`,
  org meson/hwdb copies in `/tmp/opencode/findings/org-goodixtls/`.
- Object/link check artifacts: `/tmp/opencode/findings/objs/`.
- Key current-tree citations: class fields `fpi-device.h:153-158`,
  `fpi-image-device.h:107-116`; SSM `fpi-ssm.h:62-93`; USB
  `fpi-usb-transfer.h:108-152`; Meson `meson.build:102-166,225-230` and
  `libfprint/meson.build:83-162,308-340`; tests `tests/meson.build:151-224`.
- No files in `/tmp/opencode/community-pr`,
  `/home/sugeethjsa/libfprint-v1.94.100`, or `/tmp/opencode/vyrm1n-55a2` were
  modified, committed, or pushed; no full Meson build was run in those trees.
