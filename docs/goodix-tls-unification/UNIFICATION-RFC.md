# Goodix non-MoC fingerprint drivers: test-first consolidation RFC

**Status:** working design + research for discussion in
[`goodix-fp-linux-dev/libfprint`](https://github.com/goodix-fp-linux-dev/libfprint).
**Branch:** `goodix-tls-unification` (based on the `goodix55a2-standalone` / PR #51 work).
**Date:** 2026-12-31. **Updated 2026-12-31:** three of the five cores below are
extracted and green on both bases (see §2.1); the draft org issue is at
[`ORG-ISSUE-DRAFT.md`](ORG-ISSUE-DRAFT.md) and must not be posted until
reviewed — posting procedure in [`POSTING-CHECKLIST.md`](POSTING-CHECKLIST.md).
**Detailed evidence:** see [`research/`](research/) (four reports produced by
parallel source/PR/artifact analysis; all claims there carry file/URL citations).

---

## 1. Goal

Turn the fragmented community Goodix **match-on-host / host-TLS** drivers into
one maintainable **shared protocol core + thin per-device profiles**, without
regressing the one device that is currently hardware-validated here
(`27c6:55a2`, GF3206), and land characterization tests **before** merging
implementations so the unified code is provably output-compatible.

### Non-goals (for this effort)

- Replacing NBIS/bozorth3 with the experimental SIGFM matcher (separate track).
- Supporting SPI Goodix parts in the USB core (different transport; keep separate).
- Committing finger-present captures: the zero PSK is public, so such captures
  are decryptable biometric data. Only synthetic, empty-sensor, or explicitly
  safe artifacts are committed.

---

## 2. TL;DR recommendation

### 2.1 Extraction status (as of `a6a8fe1`)

| Core | Status | Commit | Notes |
|---|---|---|---|
| `goodix-tls-proto` (framing) | **DONE** | `b65f572` | `goodix-tls-proto.[ch]`; byte-identical behavior pinned by 24-case suite |
| `goodix-tls-psk` (PSK policy) | **DONE** | `13784fe` | `goodix-tls-psk.[ch]`; PMK constants, TLV, consent/KDF policy |
| `goodix-tls-image` (image algorithms) | **DONE** | `a6a8fe1` | `goodix-tls-image.[ch]`; unpack/transpose, crop, MAD, edge-to-edge |
| `goodix-tls-session` (TLS pump) | TODO | — | OpenSSL PSK pump still in `goodix55a2.c`; extraction enables in-process loopback test |
| `goodix-tls-calib` (OTP/config) | TODO | — | OTP/CRC, median baseline, stability still 55a2-local |
| Geometry/profile descriptor + 2nd profile | TODO | — | First second profile (55x4 or 511) will exercise it |

All three DONE extractions keep bytes identical; `tests/test-goodix55a2`
(24 cases, `--tap`) and `meson test --suite drivers goodix55a2` pass on both
libfprint 1.94.5 and 1.94.100. Threshold 26 / MAD 22 / Q13 math unchanged.

1. **Do not rebase/merge the 168-commit `goodixtls` branch wholesale.** It is
   *code-revivable* — its sources parse against current headers with **one**
   hard break (`FpImageDeviceClass.algorithm`, a fork-only field) and a
   throwaway tree builds `libfprint-2.so` — but branch-level merge would import
   unvalidated profiles and regress the newer 55a2 image/calibration/cancel/PSK
   work. Effort: **S (~0.5–1 d) to compile**, **M (~1–2 wk) to merge quality**,
   **M to re-validate 55a2 hardware**, **L/blocked for 511/55x4 without hardware**.
2. **Keep PR #51 (`goodix55a2`) as the reviewed wedge.** Use `goodixtls`
   (`goodix.c`, `goodix_proto.c`, `goodix511.c`, `goodix55x4.c`) as the
   structural and command/config reference for the second and third profiles.
3. **Extract the shared core only when a second C profile actually lands**
   (rule of three). The stable shared surface is already clear: outer/inner
   framing + checksums, ACK semantics, TLS-PSK pump, preset-PSK TLV, 12-bit
   frame unpack/transpose, and the 168×48 stripe pipeline.
4. **Tests first, in four layers** (§7). Layer 0 pure golden tests are started
   (23 cases, all passing) and are the immediate, hardware-independent work.

---

## 3. Device family matrix (condensed)

All USB VID `27c6`. "TLS" = image channel inside TLS-PSK; command channel is the
plaintext `0xA0` pack framing. Full per-device detail (geometry, packed sizes,
config/OTP, PSK flags, firmware) is in
[`research/02-dumps-and-device-matrix.md`](research/02-dumps-and-device-matrix.md).

| Family / PIDs | Silicon / FW | Image geometry | PSK hash family | Best existing C / test reference |
|---|---|---|---|---|
| **55a2** (GF3206, `…RTSEC_APP_10056/10062`) | RTSEC/MilanG | 176×54 → crop 168×48 stripes, edge-to-edge | `81b8ff49…e50361` | PR #51 (this tree); tlambertz 8×pcapng |
| **55a4 / 55b4 / 5584** (GF3268/GF3208, `…RTSEC_APP_10041`) | RTSEC | 88×108, 14256 B packed | `81b8ff49…` | TheWeirdDev `goodix55b4-milan` (14 C tests, 55a4 umockdev) |
| **5503** (GF3208 `…RTSEC_APP_10062`) | RTSEC | 80×64, 7684 B | `81b8ff49…` | PR #49 (SIGFM); twitu gist |
| **5110 / 5117 / 5130(USB)** (`GF_ST411SEC_APP_121xx`) | STM32/ChicagoHS | 80×88, 10560 B packed | `ba1a8603…d72d43` | `goodixtls511`; **buxel pcapng+umockdev**; PR #50 |
| **521d / 52xd** (`GFUSB_GM168SEC_APP_10019`) | GM168 | 80×64, 7680 B | `66687aad…f2925` | `driver_52xd.py`; PR #81 notes |
| **532d / 538d / 538c** (`GF5298_GM168SEC_APP_13016`) | GM168 | 80×64 | `66687aad…` | huntervcx `goodix53xd` tests |
| **533c / 5385 / 5395 / 5335** (`GF5288_HT/GM168SEC`) | HTSEC/GTLS | 108×88, 14256 B | `66687aad…` | **PR #40 `goodix533c` umockdev fixture**; daemonhorn; 53x5 GEA KAT |
| **581a / 589a** (Xiaomi GM168) | GM168 | 80×64 | `66687aad…` | PR #48 (real OTP→checksum unit test); mrcook PSK/DPAPI KAT |
| **5e0a** (dual TLS-PSK, fw 10034) | — | — | — | PR #34 / #42 |
| **5f10** (GF3206/MilanG) | RTSEC | — | `81b8ff49…` likely | PR #36 |
| **SPI:** 5120-SPI, GXFP51A0/5187 | eSPI/GDIX | same image families | varies | `driver_51x0_spi.py`; separate transport — out of USB core scope |
| **MoC:** goodixmoc `5840/60xx/6496/6A94…` | match-on-chip | n/a | n/a | upstream `goodixmoc` + `tests/goodixmoc` — **not** part of this consolidation |

### Three PSK-hash constants must stay per-family (do not "unify" them)

- `66687aadf862bd776c8fc18b8e9f8e20089714856ee233b3902a591d0d5f2925` = SHA-256 of 32 zero bytes (GM168 / 52xd / 53xd / 53x5).
- `ba1a86037c1d3c71c3af344955bd69a9a9861d9e911fa24985b677e8dbd72d43` = SHA-256 of the 96-byte white-box provisioning blob (51x0/51x7).
- `81b8ff490612022a121a9449ee3aad2792f32b9f3141182cd01019945ee50361` = the RTSEC/55x4/55a2 PMK constant (not plain SHA-256 of zero).

---

## 4. Existing assets to build on (no need to rediscover)

### In the org fork (`goodix-fp-linux-dev/libfprint`)

- **PR #51** — standalone `goodix55a2` + image/secrets + compiled C PSK tool +
  consent-gated in-driver recovery (this branch's base).
- **PR #40 `goodix533c`** — the only committed replayable host-TLS umockdev
  fixture: `tests/goodix533c/{custom.pcapng,custom.py,device,README.md}`. Its
  README is the best write-up of the TLS-replay limit.
- **PR #48 `goodix581a`** — `tests/test-goodix581a-frame-layout.c` with two real
  64-byte OTP vectors and expected DAC/checksum outputs (a template for
  hardware-derived golden tests).
- **PR #49 (5503), #50 (5117), #34/#42 (5e0a), #35 (53x5), #36 (5f10)** —
  candidate profiles; several carry SIGFM tests/embedded images.
- Branch **`goodixtls`** (168 ahead / 23 behind `master`) — the original
  unified core: `goodix.c` (1706), `goodix_proto.c`, `goodixtls.c` (TLS-PSK
  server), `goodix511.c`, `goodix55x4.c`.

### Outside the org (highest-value data)

- **buxel/libfprint `goodixtls-upstream-mr` → `tests/goodixtls511/`**:
  `custom.pcapng` (649 KB, 1196 packets, PID 5110) + 29 KB umockdev `device` +
  `custom.py` + deterministic-emulation README. Recorded with
  `FP_DEVICE_EMULATION=1` (PSK-only cipher, fixed server random) — the one
  example that makes a TLS-family session deterministic enough to replay.
- **tlambertz/goodix-fingerprint-reversing**: eight 55a2 pcapngs (including a
  `write-0-psk` capture), ~5 MB TLS/WBDI logs, Lua dissector.
- **daemonhorn/goodix-533c-re**: finger-absent zero-PSK `capture.pcapng`
  (108 packets) + pure-Python usbmon parser.
- **TheWeirdDev/libfprint-goodix55b4-milan**: 14 C tests, in-process
  `test-goodixtls.c` memory-BIO TLS harness, 55a4 umockdev fixture.
- **goodix-fp-dump #82**: finger-free **14,256-byte raw 55a2 empty frame**
  (`55a2-empty-frame-configA.txt`) — safe image-unpack/transpose vector.
- **CWBudde/goodix-5120-linux `protocol.ini`**: 53-section independent
  framing/FDT/image oracle.
- **mrcook1e-ai/goodix-gm168sec**: ~1,678-line PSK/DPAPI KAT suite.

> Local copies of several of these exist under `/tmp/opencode/findings/` and
> `/tmp/opencode/fixscan/` on the build machine.

---

## 5. Proposed architecture

```
goodix-tls/
  goodix_tls_proto.[ch]     # 0xA0 pack/unpack, inner proto/checksum, ACK bits,
                            #   container validation, chunking (USB 64B; SPI later)
  goodix_tls_psk.[ch]       # per-family PMK-hash constants, TLV 0xbb02000x,
                            #   key-file + consent-token policy, KDF helpers
  goodix_tls_session.[ch]   # OpenSSL TLS-PSK pump over GUsb (replace the
                            #   socketpair/pthread/blocking-SSL_read code)
  goodix_tls_image.[ch]     # 12-bit 6B->4px unpack/transpose, crop, contrast,
                            #   MAD selection, edge-to-edge assembly, metrics
  goodix_tls_calib.[ch]     # OTP parse/CRC, median baseline, stability, flat-field
  profiles/
    goodix55a2.c  goodix55x4.c  goodix511.c  goodix533c.c  ...
                            # ID table, geometry, config blob, FDT, LED, quirks,
                            #   thresholds, PSK family, enroll stages
```

- A profile supplies a `GoodixTlsProfile` vtable/descriptor; the core owns the
  SSM, USB, TLS, and image pipeline. Device-specific command sequences stay in
  the profile.
- **ID/registration policy:** today the first registered driver wins for a USB
  ID (`fp-context.c`), and the hwdb generator silently dedupes. The unified
  driver must own each PID exactly once; the overlapping `27c6:55a2` claim
  between our `goodix55a2` and `goodix55x4` must be resolved by making 55a2 a
  profile of the unified driver (not two drivers in one build).
- Keep the **fail-closed PSK model** and the out-of-band C provisioning tool;
  the consent-token in-driver recovery is a 55a2 feature that should become a
  core PSK-policy feature reusable by other RTSEC profiles.

---

## 6. Test & characterization strategy

### Layer 0 — pure golden/KAT tests (no hardware) — STARTED

`tests/test-goodix55a2.c` grew from 12 to **23 cases, all passing** on both
1.94.5 (PR tree) and 1.94.100 (canonical):

- zero-PSK hash literal; Python-derived `pack(proto())` bytes for `a2/e4/20/d0`;
- TLS container build/parse + strict logical length; validation matrix;
- `0xbb020007` TLV layout; finger-metrics thresholds; crop corners/border;
- assembly 1/60-frame geometry; unpack length guard; PSK-file edge cases;
- consent-token magic/path contract.

**Next Layer-0 work (the actual "community functions output the same data"
ask):**

1. **Cross-implementation equivalence:** compile the community
   `goodixtls/goodix_proto.c` framing into a small test (or encode its outputs as
   static KATs) and assert byte-equality with `goodix55a2_build_command` for a
   shared vector set — agent analysis already shows the pack/checksum code is
   byte-identical on the `a8/00 00` vector. Add the ACK-bit quirk
   (`data[1] & 0x02` = "MCU has no config", **not** success; bit 0 is valid).
2. **OTP/config checksum KATs** from PR #48 (581a) and the 53x5/51x0 CRC vectors
   in research/02 (all five commented 51x0 CRC-8 checksums verify; 53x5 config
   checksum `→53 0f`).
3. **Frame unpack/transpose KAT** from the finger-free issue #82
   `55a2-empty-frame-configA.txt` (14,256 bytes) — safe to commit as a hex/bin
   fixture.
4. **PSK/KDF KATs:** the three PMK constants and the 52xd/55x4 HMAC firmware-KDF
   vectors (`pmk=a3a39d63…`, `pmk_hmac=0ac39058…`).
5. **Image-pipeline equivalence:** contrast/MAD/crop/stack outputs of our
   `goodix55a2-image.c` vs `goodix55x4.c` on identical synthetic stripes.

### Layer 1 — pre-TLS umockdev replay (CI, no sensor)

A full swipe `capture.pcapng` **cannot replay through the TLS handshake** as-is:
the host generates a fresh ServerHello random, so the recorded client Finished
and encrypted records fail MAC/decrypt. The proven pattern is PR #40 / the 533c
`custom.py`: replay the deterministic **pre-TLS** command sequence (firmware,
PSK hash, reset, chip ID, OTP, config, FDT) and stop before encrypted imagery.
For full TLS determinism, follow buxel's `FP_DEVICE_EMULATION=1` approach
(fixed random + PSK-only cipher) or add a test-only RNG/key hook.

### Layer 2 — in-process TLS loopback

Port the `goodix55b4` `test-goodixtls.c` memory-BIO harness: drive the driver's
TLS functions against an in-process OpenSSL PSK server. For 55a2 the `tls_*`
functions are `static` in `goodix55a2.c`; extract a `goodix55a2-tls.c` module
(which also fits the future core split) to make this linkable.

### Layer 3 — hardware-in-the-loop captures (local-only corpus)

Record one smooth swipe per device with `tests/create-driver-test.py` (needs
`umockdev`, `wireshark-cli`, one swipe; fprintd stopped). Commit only the
`device` descriptor + pre-TLS `custom.pcapng`; keep finger-present
`capture.pcapng`/PNG local. The 55a2 runbook is in research/04 §2.

---

## 7. `goodixtls` revivability — evidence summary

- All five snapshot sources pass strict `-fsyntax-only` against current
  headers except `goodix55x4.c:1454` (`FPI_DEVICE_ALGO_NBIS` /
  `class->algorithm`, fork-only — delete; NBIS is implicit).
- SSM jump/sub-SSM/data APIs, USB submit/cancellable signatures,
  `fpi_device_get_usb_device`, class fields (`bz3_threshold`, `img_width/height`,
  `nr_enroll_stages`, `scan_type`, `temp_hot/cold_seconds`), assembling and
  image flags are unchanged.
- Real porting work is plumbing: meson driver-dict format, OpenSSL ≥3 + threads,
  hwdb regeneration (enforced by the test suite), test registration, and the
  runtime PID collision.
- Quality issues to fix while porting: strict checksum enforcement, replacing
  the socketpair/pthread/blocking-`SSL_read` TLS pump, GError/overflow hardening,
  removing debug/PGM/env hacks.

Full file:line drift table and task list:
[`research/03-goodixtls-revival.md`](research/03-goodixtls-revival.md).

---

## 8. Proposed phased plan

| Phase | Deliverable | Hardware needed |
|---|---|---|
| **0 (done)** | PR #51 driver + C PSK tool; 24 golden tests on this branch | 55a2 used for read checks |
| **1** | Layer-0 cross-implementation KATs (framing/ACK/OTP/frame/PSK-KDF); commit empty-frame fixture | No |
| **2** | Pre-TLS umockdev `custom` test for 55a2 (record one swipe's non-encrypted setup) + runbook | One 55a2 swipe |
| **3** | RFC issue in the org repo with this doc + matrix; call for device owners/captures | No |
| **4 (done)** | Extract `goodix-tls-proto/psk/image` core from PR #51 (`b65f572`, `13784fe`, `a6a8fe1`); 55a2 profile green on 1.94.5 and 1.94.100 | 55a2 regression swipe |
| **5** | Add 55x4/511 profiles from `goodixtls` behind the same core, gated by their Layer-0/1 tests; resolve PID ownership | Contributors' hardware |
| **6** | In-process TLS loopback test (no deterministic-RNG hook; §9 Q4 answered) | No |

---

## 9. Open questions for maintainers

1. Is the preferred end state one `goodix-tls` driver with profiles in this
   fork, or a shared helper library plus per-family drivers?
2. Who owns the overlapping `27c6:55a2` ID between PR #51 and the `goodixtls55x4`
   work (PR #50 lineage)?
3. Can the org host the synthetic/empty-frame fixtures and pre-TLS pcaps in-tree
   given the zero-PSK/decryptability caveat?
4. ~~Is a test-only deterministic-TLS/RNG hook acceptable upstream, or should
   TLS stay covered by in-process loopback tests only?~~ **Answered:**
   in-process loopback only (memory BIO + local PSK server, as in the 55b4
   harness) once the TLS pump is extracted — no deterministic-TLS/RNG hook
   in the driver. Full-session umockdev replay stays out of scope (fresh
   ServerHello random); pre-TLS replay remains the umockdev pattern.
5. SIGFM: should the unified core expose a matcher interface so profiles can
   select NBIS vs SIGFM without forking the driver?

---

## 10. Research index (this branch)

- [`research/01-pr-inventory.md`](research/01-pr-inventory.md) — all 43 PRs + 8
  issues, test-data flags, external suites, privacy notes.
- [`research/02-dumps-and-device-matrix.md`](research/02-dumps-and-device-matrix.md)
  — device matrix, every dump/capture/log location, golden-function KATs.
- [`research/03-goodixtls-revival.md`](research/03-goodixtls-revival.md) — API
  drift, build proof, effort estimate, function equivalence map.
- [`research/04-test-harness.md`](research/04-test-harness.md) — umockdev
  pipeline, exact 55a2 recording runbook, TLS-replay cryptography limit, 12
  ready-to-add test cases.
