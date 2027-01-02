# Goodix Non-MoC (host-TLS / host-matching) Driver & Test-Data Inventory

**Research date:** 2026-12-31
**Target:** `goodix-fp-linux-dev/libfprint` (community fork of libfprint) + the wider Goodix community ecosystem
**Scope:** Every PR/issue that adds or modifies a Goodix **match-on-host / host-TLS** driver (the `goodixtls` / `goodix5xx` / `goodix55a2` / `goodix533c` / `goodix53x5` / `goodix581a` / … lineage), plus PSK/TLS tooling, unit tests, USB captures, and data dumps. `goodixmoc` (match-on-chip, USB IDs in the 6xxx range and a few others) is **out of the non-MoC scope** but its umockdev fixtures are noted as reusable harness reference.
**Method:** Read-only GitHub REST/GraphQL via authenticated `gh` (user `SugeethJSA`); all PR/issue/review/comment JSON, file lists, and selected files/attachments were saved under `/tmp/opencode/findings/raw/`. No branches, commits, PRs, issues, comments, or pushes were created. `/tmp/opencode/community-pr` and `/home/sugeethjsa/libfprint-v1.94.100` were only read.
**Our own PR #51** (`SugeethJSA/libfprint:goodix55a2-standalone`, 27c6:55a2 / GF3206) is inventoried for completeness but was **not modified**.

---

## 1. Headline findings (TL;DR)

1. **The org repo has 43 PRs and 8 issues.** The Goodix host-TLS driver PRs are **#1, #4, #6–#8, #10, #13–#15, #32, #34–#37, #39, #40, #42, #48–#51**; SIGFM matcher work is **#12, #41, #43, #44, #46, #47**; MoC/upstream/infra PRs are the remainder. Master is stale at the 2022/23 `goodixtls`+`sigfm` work; the new drivers (2025–26) all live on forks and are open.
2. **Exactly one committed, replayable Goodix host-TLS umockdev fixture exists in the org PRs: PR #40 (`goodix533c`)** — `tests/goodix533c/{custom.pcapng,custom.py,device,README.md}`. Its README is the best capture/provenance/TLS-replay analysis in the ecosystem. The pcap replays the **entire plaintext pre-TLS sequence** (nop→version→PSK-hash→reset→chip-ID→OTP→TLS ClientHello/ServerHello/identity→config→FDT→one 14,338-byte encrypted reference frame) but **cannot replay through the TLS handshake** because the embedded TLS server generates fresh random/ECDHE each run.
3. **Two Goodix host-TLS C unit-test files are committed in org PRs:** PR #51 `tests/test-goodix55a2.c` (12 GLib cases, rich synthetic protocol/image/PSK vectors + an optional uncommitted `frame_390` fixture hook) and PR #48 `tests/test-goodix581a-frame-layout.c` (4 cases with **two real captured 64-byte OTP vectors** and expected DAC/checksum outputs). PR #40 adds `capture_test.c` (hardware harness, not a unit test) and a SIGFM round-trip test.
4. **SIGFM ships its own doctest suite with one embedded 256×256 image** (`libfprint/sigfm/tests.cpp` + 404 KB `tests-embedded.hpp`, array `embedded::capture_aes3500`) in PRs #12/#34/#41/#49. It is an AES3500 image, **not** a Goodix frame, but it is a ready golden image for serialization/extraction.
5. **The richest external test suites are outside the org:** `TheWeirdDev/libfprint-goodix55b4-milan` (14 C unit tests + 3 Python tests + a 55a4 umockdev `device` file + a documented external dataset format), `mrcook1e-ai/goodix-gm168sec` (1,678-line PSK/DPAPI KAT suite), `huntervcx/...goodix53xd` (4 test files + TESTING.md), `daemonhorn/goodix53x5-libfprint` (GEA crypto KAT), `GodsQuantum/Huawei-Matebook-13-Linux` (factory-PMK/TLS-GCM tests), `Rockytkg/goodix-linux-27c6-5125` (CRC/frame/geometry tests), and `tkhs101`'s `0004-goodixtls-tests-for-the-image-pipeline.patch`.
6. **Real USB captures exist but mostly in issues/external repos, not in libfprint PRs:** the original **tlambertz 55a2 trove (8 `.pcapng` + ~5 MB WBDI/TLS logs + Lua dissector)**, a **Windows 5125 enrollment `fingerprint.pcap`** attached to `goodix-fp-dump#63` (contains finger images — biometric-sensitive), the **533c fixture pcap**, and several gists. `goodix-fp-dump` itself commits **no** pcaps/PGMs (its `firmware/` dir is empty).
7. **Three different "zero-PSK hash" constants circulate and must not be conflated** (verified by computation, see §10.4): `66687aad…` = SHA-256 of 32 zero bytes (GM168/533c TLV); `ba1a8603…` = SHA-256 of the 96-byte white-box provisioning blob (5130/HC460); `81b8ff49…` = the RTSEC/55x4/55a2 family PMK-hash constant used by `goodix55a2_zero_psk_hash()`/`goodix55b4_zero_psk_hash`.
8. **Privacy rule already established by the community (PR #40 README):** never commit a finger-present `mcu_get_image` reply because the all-zero PSK is public and anyone can decrypt it. Golden tests should therefore pin **protocol/OTP/config/frame-unpack/calibration/serialization** behavior with synthetic or finger-absent data, and treat real finger frames as local-only corpus.

---

## 2. Scope, families and device-ID map

Goodix USB IDs seen across the org PRs/issues and the wider community. "Host-TLS?" = the non-MoC target of this report.

| USB ID | Silicon / module / firmware strings seen | Family / driver lineage | Host-TLS? | Org PRs / issues | Best public data |
|---|---|---|:--:|---|---|
| 27c6:55a2 | GF3206; `GF3206_RTSEC_APP_10056/10062` | 55x4/MilanG RTSEC; `goodix55a2` standalone + `goodixtls/goodix55x4` | ✅ | PR #51; dump#82; tlambertz; mfat; vyrm1n; Ravira43; ElvinStarry | tlambertz pcaps/logs; PR#51 vectors; mfat OTP/config vectors |
| 27c6:55a4 | GF3268 (`GF3268_RTSEC_APP_10041`) | 55x4; `goodix55b4`/milan | ✅ | dump#14; weirddev-milan | 55a4 umockdev device; dataset tool; gist |
| 27c6:55b4 | GF3268/GF3208 class | 55x4; `goodix55b4` + native Milan matcher | ✅ | PR #15 (linked branch); dump#53,#55; TheWeirdDev | 14 C tests; FDT doc; constants |
| 27c6:5584 | 55x4 family | `goodix55b4` (PIDs 55b4/5584/55a4) | ✅ | dump#70 | same weirddev suite |
| 27c6:5503 | GF3208 `GF3208_RTSEC_APP_10062` (also reports GF3258 after re-key) | 5503; `goodixtls5503` | ✅ | PR #49; dump#37,#43,#78,#79,#84 | twitu gist; PR#49 SIGFM tests; issue probe logs |
| 27c6:550a | ThinkPad E14 Gen5 | no in-repo driver; Lenovo/aryak.me path | ✅ (community external) | issue #29; dump#35 | none in org |
| 27c6:550c | Lenovo Yoga 9 14IAP7 | 550c request | ✅? | dump#59 | none; PJungkamp yoga9 (no Goodix files found) |
| 27c6:5110 | STM32F411 `GF_ST411SEC_APP_121xx`; chip id `a2 04 25 00` / `a2052200` variant | original `goodix5110`→`goodixtls511` | ✅ | PR #1,#4,#6–#8,#10,#13–#15,#37,#39; buxel; WillNigel23 | buxel analysis/corpus tooling; dump#77,#83 |
| 27c6:5117 | GF3658; 80×88/64×80 ChicagoHS | `goodixtls511` | ✅ | PR #32 (closed), #50 (open); issue #31; dump#3,#27; gulp; Twyx22; tkhs101; Raphael-Bely | PR#50 PSK doc; tkhs101 image-pipeline test patch; dump#3 image |
| 27c6:5125 | Huawei/Honor; `GF_ST411SEC_APP_12508/12509` | 51x7-compatible; Rockytkg 5125/5135 | ✅ | dump#20,#56–#63; Rockytkg | **fingerprint.pcap** (#63); gists; Rockytkg tests |
| 27c6:5130 | Huawei MateBook; HC32F460 `GF_HC460SEC_APP_12410` / IAP `MILAN_HC460SEC_IAP_12402` | `goodixtls511` + 2-line PID patch | ✅ | issue #33; sorcnr; buxel | PSK hash + firmware CRC in issue; sorcnr scripts/patch |
| 27c6:5135 | 5125/5135 module | Rockytkg stack | ✅ | Rockytkg repo | same tests |
| 27c6:581a | Xiaomi GM168 / RedmiBook; `GM168SEC`; 80×64 | `goodix581a` (goodixtls) | ✅ | PR #48; issue #38; dump#64; Space-Dev0; Bezzerker; asudarsanan | PR#48 OTP vectors + 6 log attachments; Space-Dev0 tools |
| 27c6:589a | GM168SEC | `goodix-gm168sec` | ✅ | issue #28; dump#86; mrcook1e-ai | screenshot; 1,678-line PSK/DPAPI test |
| 27c6:5e0a | fw 10034 | `goodixtls5e0a` (dual TLS-PSK) | ✅ | PR #34, #42; dump#71; carminezac | PR#34 RE docs + extract_psk/whitebox scripts |
| 27c6:5f10 | GF3206 / MilanG | `goodix5f10` | ✅ | PR #36; dump#65; gilberg-vrn; Sbenazar | dump#65 `wb_pure.py`; Sbenazar PSK repo |
| 27c6:533c | GF5288 `GF5288_GM168SEC_APP_13016`; 108×88 12-bit | `goodix533c` native + SIGFM; nikicat `driver_53xc.py` | ✅ | PR #40; dump#72,#73,#75,#76; daemonhorn; nikicat; hellqvio86(Rust); legolabs | **best fixture pcap**; parent repo capture.pcapng + tools/findings |
| 27c6:5385 / 5395 / 5335 | HTK32/HTSEC `GF5288_HTSEC_APP_10011/10020` | `goodix53x5` (wrapless/GTLS) | ✅ | PR #35; dump#7,#8,#10,#19,#24–#26,#28; daemonhorn goodix53x5 | GEA crypto KAT; firmware bins; dumper |
| 27c6:538d / 538c / 5301 | GF5298 `GF5298_GM168SEC_APP_13016`; Dell Inspiron | `goodix53xd` | ✅ | issue #45; dump#1,#31,#66; huntervcx; BaptistePignier; gj2908; Suryavamsi53 | huntervcx test suite; BaptistePignier branch |
| 27c6:521d / 52xd | `GFUSB_GM168SEC_APP_10019` | `goodix52xd` | ✅ | dump#16,#41,#44,#81; zmievsa; mudoker | PR#81 capture params/threshold tables |
| 27c6:5840 / 60xx | — | **goodixmoc (MoC)** | ❌ MoC | upstream goodixmoc; PR#2 (6A94) | `tests/goodixmoc/{custom.pcapng,custom.py,device}` (MoC reference only) |
| 27c6:6A94 | — | goodixmoc PID addition | ❌ MoC | PR #2 | — |
| (SPI) GXFP51A0 / GXFP5187 | MateBook EC/eSPI, not USB | `goodix51a0` (SPI TLS) | ⚠️ adjacent (not USB host-TLS) | dump#69; GodsQuantum; delitdesnoyers06 | factory PMK + TLS-GCM tests |

> Note: `27c6:5130` ships in **two transports** — the USB CDC `goodixtls511` device in issue #33, and an unrelated eSPI `/dev/gxfp` part (`Void755/gxfp_linux_driver`) that must not be confused.

---

## 3. Master PR table — all 43 PRs (open + closed + merged)

Flags: **UT** = C/C++ unit test in the PR; **UMOCK** = `tests/<driver>/{device,custom.py,custom.pcapng}`; **PCAP** = any pcap/cap/ioctl; **PYTOOL** = Python capture/provision/analysis tool; **EMBVEC** = `tests-embedded.hpp`/embedded vectors; **DUMP** = committed image/frame/binary dump.

| # | State | Device ID(s) | Area / driver | Title | Author | Created | Updated | Head `repo:branch` | +/- (files) | Test/data |
|--:|:--|:--|:--|:--|:--|:--|:--|:--|--:|:--|
| [51](https://github.com/goodix-fp-linux-dev/libfprint/pull/51) | OPEN | 55a2 (GF3206) | TLS | Add Goodix GF3206 (27c6:55a2) standalone driver + PSK tooling | SugeethJSA | 2026-12-31 | 2026-12-31 | SugeethJSA/libfprint:`goodix55a2-standalone` | +5581/-2 (17) | UT+PYTOOL |
| [50](https://github.com/goodix-fp-linux-dev/libfprint/pull/50) | OPEN | 5117 (GF3658); shares 5110 stack | TLS | goodixtls511: add Goodix 27c6:5117 (GF3658) support with SIGFM | Twyx22 | 2026-12-27 | 2026-12-27 | Twyx22/libfprint:`goodix-5117-sigfm` | +4127/-3 (16) | - |
| [49](https://github.com/goodix-fp-linux-dev/libfprint/pull/49) | OPEN | 5503 (GF3208) | TLS | goodixtls5503: add driver for Goodix 27c6:5503 (SIGFM) | Limplom | 2026-10-31 | 2026-11-24 | Limplom/libfprint:`goodix5503` | +7413/-162 (29) | UT+EMBVEC |
| [48](https://github.com/goodix-fp-linux-dev/libfprint/pull/48) | OPEN | 581a (GM168) | TLS | Add support for Goodix 27c6:581a fingerprint sensor | Space-Dev0 | 2026-10-21 | 2026-12-26 | Space-Dev0/libfprint-goodix581a:`goodix581a` | +3840/-106 (27) | UT |
| [47](https://github.com/goodix-fp-linux-dev/libfprint/pull/47) | OPEN | (sigfm core; 538d user) | SIGFM | sigfm: Fix match deduplication keeping one match per row | BaptistePignier | 2026-10-20 | 2026-10-20 | BaptistePignier/libfprint:`sigfm-fix-match-dedup` | +5/-2 (1) | - |
| [46](https://github.com/goodix-fp-linux-dev/libfprint/pull/46) | OPEN | (sigfm core; 538d user) | SIGFM | fp-print: Fix SIGFM serialization buffers release | BaptistePignier | 2026-10-20 | 2026-10-20 | BaptistePignier/libfprint:`sigfm-fix-serialize` | +2/-2 (1) | - |
| [44](https://github.com/goodix-fp-linux-dev/libfprint/pull/44) | OPEN | ELAN 3104 (not Goodix) | SIGFM | elanspi: Add PID 04F3:3104 support, enable SIGFM OpenCV matcher, and adaptive enroll/verify thresholds | Neutron84 | 2026-09-20 | 2026-09-20 | Neutron84/libfprint:`feat/elan3104-adaptive-sigfm` | +164/-34 (2) | - |
| [43](https://github.com/goodix-fp-linux-dev/libfprint/pull/43) | OPEN | ELAN 3128 (not Goodix) | SIGFM | elanspi: Add PID 04F3:3128 support and enable SIGFM OpenCV matcher | manishdhiman1 | 2026-09-13 | 2026-11-15 | manishdhiman1/libfprint:`elan-spi-sigfm` | +779/-24 (10) | - |
| [42](https://github.com/goodix-fp-linux-dev/libfprint/pull/42) | OPEN | 5e0a | TLS | Add goodixtls5e0a driver for Goodix 27c6:5e0a | jitendradara12 | 2026-09-06 | 2026-09-26 | jitendradara12/libfprint:`add-goodixtls-5e0a` | +5627/-2 (15) | - |
| [41](https://github.com/goodix-fp-linux-dev/libfprint/pull/41) | OPEN | ELAN 3212 (not Goodix) | SIGFM | elanspi: add ELAN7001 support for HID PID 04F3:3212 and use SIGFM matching | EleazarGamezD | 2026-09-06 | 2026-09-06 | EleazarGamezD/libfprint:`elanspi-3212-sigfm` | +6626/-120 (23) | UT+EMBVEC |
| [40](https://github.com/goodix-fp-linux-dev/libfprint/pull/40) | OPEN | 533c (GF5288/GM168SEC) | TLS | goodix533c: add native driver (FpDeviceClass + SIGFM), verified on real hardware | daemonhorn | 2026-08-23 | 2026-08-23 | daemonhorn/libfprint:`goodix533c-open-capture` | +5404/-6 (26) | UT+UMOCK+PCAP+PYTOOL |
| [39](https://github.com/goodix-fp-linux-dev/libfprint/pull/39) | OPEN | 511/5117 | TLS | goodixtls511: disable the temperature model so enrolment can finish | finikorg | 2026-08-19 | 2026-08-19 | finikorg/libfprint:`thermal-fix` | +7/-0 (1) | - |
| [37](https://github.com/goodix-fp-linux-dev/libfprint/pull/37) | OPEN | 511/5117 | TLS | fix: enable sigfm for goodix511 and fix Debian build | Mounstroya | 2026-06-08 | 2026-08-19 | Mounstroya/libfprint:`fix/debian-build-and-goodix511-sigfm` | +24/-12 (3) | - |
| [36](https://github.com/goodix-fp-linux-dev/libfprint/pull/36) | OPEN | 5f10 (GF3206/MilanG) | TLS | Add Goodix 27c6:5f10 (GF3206) support with SIGFM matching | gilberg-vrn | 2026-06-05 | 2026-06-16 | gilberg-vrn/libfprint:`goodix5f10-sigfm` | +1661/-39 (21) | - |
| [35](https://github.com/goodix-fp-linux-dev/libfprint/pull/35) | OPEN | 5395/5335/5385 (53x5/HTK32) | TLS | Add driver for Goodix 53x5 series (27c6:5395, 27c6:5335, 27c6:5385) | W3D3 | 2026-04-07 | 2026-05-30 | W3D3/libfprint:`goodix53x5-driver` | +3241/-6 (8) | - |
| [34](https://github.com/goodix-fp-linux-dev/libfprint/pull/34) | OPEN | 5e0a (fw10034) | TLS | Add Goodix 27c6:5e0a (fw 10034) driver with dual TLS-PSK and SIGFM | carminezac | 2026-03-25 | 2026-04-16 | carminezac/libfprint:`goodixtls` | +18178/-82 (53) | UT+PYTOOL+EMBVEC |
| [32](https://github.com/goodix-fp-linux-dev/libfprint/pull/32) | CLOSED | 5117 | TLS | Add Goodix 27c6:5117 support | gulp | 2026-01-09 | 2026-01-09 | gulp/libfprint-1:`goodix-5117-support` | +4034/-2 (17) | - |
| [27](https://github.com/goodix-fp-linux-dev/libfprint/pull/27) | MERGED | goodixmoc + upstream sync | infra/upstream | Another fix | mpi3d | 2022-12-29 | 2022-12-29 | (deleted fork):`master` | +3225/-281 (61) | UMOCK+PCAP+PYTOOL |
| [26](https://github.com/goodix-fp-linux-dev/libfprint/pull/26) | MERGED | goodixmoc + upstream sync | infra/upstream | Fix #22 | mpi3d | 2022-12-29 | 2022-12-29 | (deleted fork):`master` | +3120/-247 (57) | UMOCK+PCAP+PYTOOL |
| [25](https://github.com/goodix-fp-linux-dev/libfprint/pull/25) | MERGED | packaging | infra/upstream | Update package generation | rootd | 2022-12-29 | 2022-12-29 | rootd/libfprint:`sigfm` | +9/-5 (1) | - |
| [24](https://github.com/goodix-fp-linux-dev/libfprint/pull/24) | MERGED | packaging | infra/upstream | Update package generation | rootd | 2022-12-29 | 2022-12-29 | rootd/libfprint:`goodixtls` | +9/-5 (1) | - |
| [23](https://github.com/goodix-fp-linux-dev/libfprint/pull/23) | MERGED | packaging | infra/upstream | Update package generation | rootd | 2022-12-29 | 2022-12-29 | rootd/libfprint:`master` | +230/-95 (5) | - |
| [21](https://github.com/goodix-fp-linux-dev/libfprint/pull/21) | MERGED | upstream sync (goodixmoc) | infra/upstream | Update to newest libfprint version | rootd | 2022-12-28 | 2022-12-28 | (deleted fork):`master` | +3120/-247 (57) | UMOCK+PCAP+PYTOOL |
| [20](https://github.com/goodix-fp-linux-dev/libfprint/pull/20) | MERGED | repo hygiene | infra/upstream | Remove .vscode, adjust .gitignore | rootd | 2022-12-28 | 2022-12-29 | rootd/libfprint:`sigfm_clean` | +1/-101 (5) | - |
| [19](https://github.com/goodix-fp-linux-dev/libfprint/pull/19) | MERGED | repo hygiene | infra/upstream | Remove .vscode, adjust .gitignore | rootd | 2022-12-28 | 2022-12-29 | rootd/libfprint:`goodixtls_clean` | +1/-101 (5) | - |
| [18](https://github.com/goodix-fp-linux-dev/libfprint/pull/18) | MERGED | CI | infra/upstream | Add workflow config | rootd | 2022-12-28 | 2022-12-29 | rootd/libfprint:`sigfm` | +67/-101 (6) | - |
| [17](https://github.com/goodix-fp-linux-dev/libfprint/pull/17) | MERGED | CI | infra/upstream | Add workflow config | rootd | 2022-12-28 | 2022-12-29 | rootd/libfprint:`goodixtls` | +67/-101 (6) | - |
| [16](https://github.com/goodix-fp-linux-dev/libfprint/pull/16) | MERGED | packaging | infra/upstream | Automatically generate .deb/.rpm/ArchLinux packages | rootd | 2022-12-28 | 2022-12-29 | rootd/libfprint:`master` | +156/-0 (2) | - |
| [15](https://github.com/goodix-fp-linux-dev/libfprint/pull/15) | MERGED | 511/5xx API (55b4 branch linked) | TLS | Implement goodix5xx api | 0x00002a | 2022-11-11 | 2022-12-28 | 0x00002a/libfprint:`0x2a/feat/goodix5xx-api` | +813/-533 (4) | - |
| [14](https://github.com/goodix-fp-linux-dev/libfprint/pull/14) | MERGED | 511 | infra/upstream | add waiting for finger up from device before reporting finger up | 0x00002a | 2022-11-09 | 2022-11-09 | 0x00002a/libfprint:`0x2a/feat/goodix511-finger-up` | +26/-1 (1) | - |
| [13](https://github.com/goodix-fp-linux-dev/libfprint/pull/13) | MERGED | 511 | TLS | misc fixes for goodix511 | 0x00002a | 2022-11-06 | 2022-11-09 | 0x00002a/libfprint:`0x2a/fix/goodixtls-misc` | +1899/-1773 (8) | - |
| [12](https://github.com/goodix-fp-linux-dev/libfprint/pull/12) | MERGED | SIGFM | SIGFM | Integrate sigfm algorithm | 0x00002a | 2022-11-06 | 2022-11-20 | 0x00002a/libfprint:`0x2a/feat/sigfm` | +6551/-121 (18) | UT+EMBVEC |
| [11](https://github.com/goodix-fp-linux-dev/libfprint/pull/11) | MERGED | upstream sync | infra/upstream | Upstream | mpi3d | 2022-06-13 | 2022-06-13 | (deleted fork):`master` | +1398/-865 (45) | UMOCK+PCAP+PYTOOL |
| [10](https://github.com/goodix-fp-linux-dev/libfprint/pull/10) | MERGED | 5110 | TLS | Feat 5110 images | mpi3d | 2022-06-13 | 2022-06-13 | 0x00002a/libfprint:`feat-5110-images` | +1245/-367 (7) | - |
| [9](https://github.com/goodix-fp-linux-dev/libfprint/pull/9) | MERGED | upstream 1.94.1 (goodixmoc) | infra/upstream | Upgrade libfprint fork to 1.94.1 for latest fprintd compatibility | nilathedragon | 2021-10-25 | 2021-10-27 | Infinytum/libfprint:`master` | +3472/-698 (49) | UMOCK+PCAP+DUMP |
| [8](https://github.com/goodix-fp-linux-dev/libfprint/pull/8) | MERGED | 5110 | TLS | Feat 5110 images | mpi3d | 2021-09-08 | 2021-09-08 | 0x00002a/libfprint:`feat-5110-images` | +343/-97 (4) | - |
| [7](https://github.com/goodix-fp-linux-dev/libfprint/pull/7) | MERGED | 5110 | TLS | Feat 5110 images | mpi3d | 2021-09-06 | 2021-09-06 | 0x00002a/libfprint:`feat-5110-images` | +238/-114 (4) | - |
| [6](https://github.com/goodix-fp-linux-dev/libfprint/pull/6) | MERGED | 5110 | TLS | Feat 5110 images | mpi3d | 2021-09-04 | 2021-09-04 | 0x00002a/libfprint:`feat-5110-images` | +741/-286 (7) | - |
| [5](https://github.com/goodix-fp-linux-dev/libfprint/pull/5) | MERGED | merge | infra/upstream | Merge | mpi3d | 2021-07-02 | 2021-07-02 | (deleted fork):`master` | +215/-180 (6) | - |
| [4](https://github.com/goodix-fp-linux-dev/libfprint/pull/4) | MERGED | goodixtls initial | infra/upstream | Merge dev | mpi3d | 2021-06-25 | 2021-06-25 | goodix-fp-linux-dev/libfprint:`dev` | +1691/-3 (15) | - |
| [3](https://github.com/goodix-fp-linux-dev/libfprint/pull/3) | MERGED | upstream merge | infra/upstream | Merge the upstream | mpi3d | 2021-06-25 | 2021-06-25 | (deleted fork):`master` | +33888/-256 (36) | PCAP+DUMP |
| [2](https://github.com/goodix-fp-linux-dev/libfprint/pull/2) | MERGED | goodixmoc 6A94 | MoC | goodixmoc: Add PID 6A94 | mpi3d | 2021-06-14 | 2021-06-15 | (deleted fork):`master` | +2/-0 (2) | - |
| [1](https://github.com/goodix-fp-linux-dev/libfprint/pull/1) | MERGED | 5110 -> goodixtls/OpenSSL | TLS | Renamed goodix5110 to goodixtls, Implemented linking against OpenSSL | rootd | 2021-06-04 | 2021-10-30 | goodix-fp-linux-dev/libfprint:`openssl-init` | +12/-447 (5) | - |

---

## 4. Master issue table — all 8 issues

| # | State | Device | Title | Author | Created | Comments | Capture/dump attached? |
|--:|:--|:--|:--|:--|:--|--:|:--|
| [45](https://github.com/goodix-fp-linux-dev/libfprint/issues/45) | OPEN | 538d | sigfm: match deduplication keeps one match per image row, and fp_print_serialize frees a GPtrArray with g_clear_object | BaptistePignier | 2026-10-20 | 2 | No capture; two commit links + branch; sanitizer/OOB notes |
| [38](https://github.com/goodix-fp-linux-dev/libfprint/issues/38) | OPEN | 581a | Goodix FingerPrint 27c6:581a (Xiaomi Mi Notebook Ultra) | brahma2242p | 2026-08-10 | 0 | No attachment; reporter offers lsusb/capture (0 comments) |
| [33](https://github.com/goodix-fp-linux-dev/libfprint/issues/33) | OPEN | 5130 | Add support for Goodix 27c6:5130 (Huawei MateBook) | sorcnr | 2026-02-06 | 2 | No file attachment; full lsusb in body; links external guide/repo + PSK hash/firmware CRC |
| [31](https://github.com/goodix-fp-linux-dev/libfprint/issues/31) | CLOSED | 5117 | Goodix 27c6:5117 not detected by fprintd on Ubuntu 22.04 (libfprint 1.94.5 built manually) | webmavie | 2025-10-28 | 2 | No capture; diagnostic Q&A only |
| [30](https://github.com/goodix-fp-linux-dev/libfprint/issues/30) | OPEN | — | builddir error | kiveno | 2024-11-09 | 0 | Build issue only |
| [29](https://github.com/goodix-fp-linux-dev/libfprint/issues/29) | CLOSED | 550a | ThinkPad E14 Gen 5 (27c6:550a) | redscorpse | 2023-08-24 | 2 | No capture; links external Lenovo/aryak.me guide |
| [28](https://github.com/goodix-fp-linux-dev/libfprint/issues/28) | CLOSED | 589a | Support Goodix 27c6:589a sensor | mksvdmtr | 2023-05-26 | 1 | **1 screenshot PNG** (user-attachments asset) + external repo mrcook1e-ai/goodix-gm168sec |
| [22](https://github.com/goodix-fp-linux-dev/libfprint/issues/22) | CLOSED | — | Rebase code | rootd | 2022-12-29 | 2 | Rebase coordination only |

---

## 5. Detailed PR findings (Goodix TLS / PSK / SIGFM)

### 5.1 PR #51 — `goodix55a2` standalone + PSK tooling *(our PR; read-only here)*
- **State/meta:** OPEN, author `SugeethJSA`, created/updated 2026-12-31, head `SugeethJSA/libfprint:goodix55a2-standalone`; 17 files, **+5581/−2**.
- **Driver files:** `libfprint/drivers/goodix55a2.c/.h`, `goodix55a2-image.c`, `goodix55a2-secrets.c/.h`, `goodix55a2-psk-provision.h`, `goodix55a2-psk-tool.c`; `tests/test-goodix55a2.c`; `tools/goodix55a2/{README.md,check_psk.py,goodix55a2_device.py,provision_zero_psk.py,recover_windows_psk.py}`; `tests/meson.build`, hwdb.
- **Test data in PR:** a 561-line GLib unit test with **fully synthetic inline vectors** (see §10). It also contains an **optional real-fixture test** `test_real_fixture` gated on `GOODIX55A2_FIXTURE_DIR`, expecting `frame_390.packed.bin` + `frame_390.native_u16le.bin`; **those binaries are NOT committed** (test skips without the env var). No pcap/umockdev dir. Python tools embed the canonical 96-byte white-box blob and `ZERO_PSK_HASH=81b8ff49…`.
- **External attribution in body:** protocol derived from `goodix-fp-dump`, `Ravira43`, `mfat/goodix-55a2-linux`, `tlambertz/goodix-fingerprint-reversing`, and the ElvinStarry `goodix55a2` lineage; the `goodix55x4` edge-to-edge stripe approach from `Ravira43/libfprint` / `vyrm1n/libfprint-goodix-55a2` (libfprint 1.94.6).

### 5.2 PR #40 — `goodix533c` native driver + the only committed host-TLS umockdev fixture ⭐
- **State/meta:** OPEN, author `daemonhorn`, 2026-08-23, head `daemonhorn/libfprint:goodix533c-open-capture`; 26 files, **+5404/−6**.
- **Driver:** `libfprint/drivers/goodix533c/{goodix533c.c/.h,goodix533c-auth,enroll,match,-private}.c/.h` + `capture_test.c`; reuses `goodixtls/goodix.c,goodix.h,goodix5xx.c/.h`; SIGFM under `sigfm/`.
- **Test data (committed):**
  - `tests/goodix533c/custom.pcapng` (26,920 B; pcapng, linktype 220 USB_LINUX_MMAPPED; **108 EPBs**; 24 bulk-IN + 21 bulk-OUT payload-bearing records plus 6 control records; bulk-IN totals **14,835 B** (matching the README's 26 IN completions, two zero-length), 16,243 payload bytes overall).
  - `tests/goodix533c/device` (9,217 B umockdev sysfs record, `PRODUCT=27c6/533c/100`, bus 3 dev 6).
  - `tests/goodix533c/custom.py` (3,898 B; **discovery + feature-flag assertions only**, deliberately no `open_sync()`).
  - `tests/goodix533c/README.md` (13,647 B) — full provenance, kernel-lockdown/VM capture story, bus-relabel fix, and the TLS-nondeterminism replay limit.
  - `sigfm/tests/test_sigfm_roundtrip.cpp` (7,452 B; standalone synthetic 108×88 blob-grid round-trip/self-match ≥150).
- **Pcap contents (independently decoded for this report; transcript saved at `raw/goodix533c_pcap_transcript.txt`):** firmware `GF5288_GM168SEC_APP_13016`; PSK-hash TLV reply `00` + `66687aadf862bd776c8fc18b8e9f8e20089714856ee233b3902a591d0d5f2925`; chip-ID reply `a1 00 22 54`; 32-byte OTP `c6266b542c1efa686ab40202081a58da189a5f70a5aa9d7092a500e0b0f5e134`; FDT `0x36` reply `00 99 09 cf 01 eb 01 e6 …`; plaintext TLS handshake (device=ClientHello, host embedded server=ServerHello; `Client_identity` visible); then `0xd4`, config upload (`0x90`/`0x92`/`0x94`/`0x96`/`0x98`/`0x9a`), FDT arm, and one **14,338-byte encrypted `0x20` image frame** (`17 03 03 37 f0 …`).
- **Caveat:** `custom.py`'s long header still describes the *old redacted* capture (zero bulk-IN payload); the README was rewritten after the VM re-capture and is authoritative — the committed pcap is payload-complete. Both agree the test stays discovery-only because TLS bytes are non-replayable.
- **Parent project:** `daemonhorn/goodix-533c-re` (see §8.4) holds the original `tests/goodix533c/capture.pcapng`, golden/fixture capture scripts, `tools/decode_capture.py`/`parse_capture.py`, and `findings/`.

### 5.3 PR #48 — `goodix581a` (27c6:581a) with real OTP golden vectors + attached logs
- **State/meta:** OPEN, author `Space-Dev0`, created 2026-10-21, updated 2026-12-26 (very active), head `Space-Dev0/libfprint-goodix581a:goodix581a`; 27 files, **+3840/−106**.
- **Test:** `tests/test-goodix581a-frame-layout.c` (252 lines, 4 GLib cases) — see §10.3/§10.5 for the embedded **FT and MT 64-byte OTP arrays** and expected DAC/tcode/diff/checksum values. Also modifies `examples/img-capture.c` and `tests/meson.build`.
- **Discussion data (PR comments):** six downloadable text attachments (§9.2); extensive **aggregate-only** frame geometry measurements (80×64 physical, 7,680 bytes 12-bit packed, column-major index mapping, contrast spans, N-frame averaging experiments) — the reporter `Vsevo` explicitly declined to post raw fingerprints. Maintainer posts score distributions (genuine inliers 11–40, impostor 3–8) and describes `GOODIX_581A_DUMP_DIR` PGM dumps (local only).
- **External repo:** `Space-Dev0/goodix-fingerprint-drivers` (Python tools: `diagnose_581a.py`, `capture_581a_live.py`, `interactive_capture_581a.py`, `handshake_581a.py`, `provision_psk_581a.py`, `test_*.py`, plus a C patch and 6 docs).

### 5.4 PR #49 — `goodixtls5503` (27c6:5503)
- OPEN, `Limplom`, 2026-10-31→11-24, `Limplom/libfprint:goodix5503`; 29 files, **+7413/−162**. Adds `goodix5503.c/.h` on the goodixtls stack + SIGFM. Test content is the generic SIGFM suite (`sigfm/tests.cpp`, 404 KB `tests-embedded.hpp`). Body documents all-zero PSK re-key via goodix-fp-dump, PMK-hash check at `0xbb020007`, `GOODIX_DUMP_DIR` PGM output, and references dump#84/#79/#43. A commenter (`twitu`) reports stalls and links a gist (§9.3).

### 5.5 PR #50 and #32 — 5117 / GF3658
- **#50** OPEN `Twyx22`, 2026-12-27, `Twyx22/libfprint:goodix-5117-sigfm`; 16 files +4127/−3. Full `goodixtls/` multi-device stack (`goodix.c`, `goodix5xx.c`, `goodix511.c`, `goodix_proto.c`, `goodixtls.c`) + SIGFM + **`docs/goodix511-tls-psk.md`** (PSK file provisioning via `GOODIX_TLS_PSK_FILE`; explicitly does **not** publish a recovered key). No unit test/umockdev.
- **#32** CLOSED `gulp`, 2026-01-09, `gulp/libfprint-1:goodix-5117-support`; 17 files +4034/−2 — earlier 5117 stack (same file shape, no tests). `gulp/libfprint` still exists.

### 5.6 PR #42 and #34 — 5e0a
- **#42** OPEN `jitendradara12`, 2026-09-06, 15 files +5627/−2 — `goodix5e0a.c/.h` on goodixtls; no tests.
- **#34** OPEN `carminezac`, 2026-03-25→04-16, `carminezac/libfprint:goodixtls`; **53 files +18178/−82** — the large "dual TLS-PSK + SIGFM" drop. Includes the generic SIGFM tests, **`tools/extract_psk.py`**, **`whitebox_crack.py`**, **`whitebox_encrypt.py`**, and ~15 research docs (`RE_IMAGE_PROCESSING.md`, `RE_PSK_*.md`, `RE_FDT_*.md`, `RE_SCAN_*.md`, `RE_WHITEBOX_*.md`, `PORTING_5E0A.md`, etc.). Body links `carminezac/libfprint-goodix:tools/extract_psk.py`. No umockdev/pcap.

### 5.7 PR #36 — 5f10 (GF3206/MilanG)
OPEN `gilberg-vrn`, 2026-06-05, 21 files +1661/−39; `goodix5f10.c/.h` + per-driver decode/process hooks in `goodix5xx` + SIGFM. No tests. Companion dump PR **goodix-fp-dump#65** adds `driver_5f10.py` + `wb_pure.py` (pure-Python white-box). Related external: `Sbenazar/goodix-5f10-libfprint` (★19) and `Sbenazar/goodix-5f10-psk` (offline PSK recovery).

### 5.8 PR #35 — 53x5 series (5395/5335/5385)
OPEN `W3D3`, 2026-04-07→05-30, 8 files +3241/−6; `goodix53x5/{goodix53x5.c/.h,goodix53x5_proto.c/.h}`. No tests in PR; body points to goodix-fp-dump Python reference and `W3D3/libfprint:goodix53x5-driver` (Nix config link). The mature test/crypto work for this family lives in `daemonhorn/goodix53x5-libfprint` (§8.4).

### 5.9 PR #39 / #37 — 511 fixes
- #39 `finikorg` (2026-08-19): 7-line temperature-model disable in `goodix511.c`.
- #37 `Mounstroya` (2026-06-08→08-19): SIGFM enable + Debian build + per-frame contrast normalization; reviewer `finikorg` comments on raw-frame narrow bands. No tests.

### 5.10 Historical goodixtls / 5110 work (2021–2022)
- **#1** (merged 2021-06-04, rootd): renamed `goodix5110`→`goodixtls`, OpenSSL linking. **#4** "Merge dev" introduces `goodixtls/{goodix,goodix_proto,goodixtls}.c/.h`. **#6/#7/#8/#10** "Feat 5110 images" (mpi3d, commits authored by 0x00002a) iterate image capture; **#13** "misc fixes for goodix511" (8 files, large churn), **#14** finger-up wait, **#15** "Implement goodix5xx api" (4 files +813/−533; body links `TheWeirdDev/libfprint:55b4-experimental` and proposes the `goodixtls` integration branch). None add tests.

### 5.11 SIGFM matcher PRs
- **#12** (merged 2022-11-06→20, 0x00002a): "Integrate sigfm algorithm", 18 files +6551/−121 — adds `libfprint/sigfm/{sigfm.cpp/.hpp,binary.hpp,img-info.hpp,meson.build,tests.cpp,tests-embedded.hpp}`. The embedded image is `embedded::capture_aes3500[256*256]`.
- **#46/#47** (OPEN, BaptistePignier, 2026-10-20): two small correctness fixes from the 538d port — `fp_print_serialize` GPtrArray misuse and the `match::operator<` row-only dedup bug (plus Lowe ratio 0.75→0.8). Issue **#45** carries the analysis and branch `BaptistePignier/libfprint:goodix53xd-sigfm`.
- **#41/#43/#44** are ELAN SPI drivers that enable SIGFM (not Goodix), but #41/#43 also carry the generic SIGFM test files; #43 accidentally commits `tests/__pycache__/*.pyc`.

### 5.12 MoC / upstream-sync PRs (reference harness only — not non-MoC targets)
- **#27/#26/#21** (mpi3d/rootd, Dec 2022) and **#9** (nilathedragon/Infinytum, Oct 2021, libfprint 1.94.1), **#11** (Jun 2022), **#3** (Jun 2021) repeatedly import upstream umockdev infrastructure including **`tests/goodixmoc/{custom.pcapng,custom.py,device}`**, `tests/capture.py`, `umockdev-test.py`, `virtual-image.py`, and many non-Goodix capture fixtures (aes2501, elan-cobo, uru4000, synaptics, elanspi `.ioctl`+`.png`). These are the **structural template** for a future `tests/goodixtls*/` umockdev test, but the `goodixmoc` pcap exercises the MoC protocol, not host-TLS.
- **#2** adds goodixmoc PID 6A94. **#5,#16–#20,#23–#25** are merge/CI/packaging/hygiene.

---

## 6. Device-support issues — data attached?

- **#38 (581a, OPEN, 2026-08-10, brahma2242p):** bare device request; reporter offers `lsusb -v`/goodix-fp-dump capture but **nothing attached, 0 comments**. (The substantive 581a data is on PR #48 and dump#64.)
- **#33 (5130, OPEN, 2026-02-06, sorcnr; 2 comments incl. KhalidSaud):** no file attachment, but the body/comment contain a full CDC descriptor and high-value **inline vectors**: all-zero 96-byte `PSK_WHITE_BOX` hash `ba1a86037c1d3c71c3af344955bd69a9a9861d9e911fa24985b677e8dbd72d43`; firmware `GF_HC460SEC_APP_12410` **94,688 bytes, CRC-32/MPEG-2 `0xb8a31df9`**; IAP name `MILAN_HC460SEC_IAP_12402`; TLS cipher `TLS-PSK-WITH-AES-128-GCM-SHA256`; chip `0x2504`, 80×88/64×80. Points to **`sorcnr/goodix-27c6-5130-linux`** (guide + `extract_firmware.py` + `provision_iap_psk.py` + `goodixtls511-add-5130.patch`) and `buxel/libfprint-27c6-5110`. Explicitly distinguishes the eSPI `Void755/gxfp_linux_driver`.
- **#29 (550a, CLOSED 2023-08-24):** no capture; resolution is the external Lenovo/aryak.me blog path.
- **#28 (589a, CLOSED 2023-05-26; comment 2026-12-12):** original body empty; the closing comment posts **one 1280×640 PNG screenshot** (`user-attachments/assets/b590df43-…`, downloaded to `raw/attachments/issue28_screenshot.png`) and repo **`mrcook1e-ai/goodix-gm168sec`**.
- **#31 (5117, CLOSED 2025-10-28):** diagnostic Q&A; maintainer `egormanga` clarifies 5xxx = MoH/host, not MoC; no capture.
- **#45 (538d, OPEN):** two bug analyses with commit links and branch; later comment from `huntervcx` points to a working driver+tests repo. No attachments.
- **#30** build/meson issue; **#22** rebase coordination — no data.

---

## 7. The `goodix-fp-dump` hub (55 issues, 30 PRs)

This Python project is the protocol reference the C drivers were ported from. Its tree contains the drivers (`goodix.py`, `protocol.py`, `tool.py`, `driver_51x0/51x7/52xd/53x5/53xd/5503/55x4.py`, `wrapless.py`, flashers/dumpers) and a `wireshark/` README, but **no pcap/PGM/binary fixtures are committed** (`firmware/` is empty and gitignored). Data lives in issues/PRs:

**Most data-rich threads**
- **#63 (5125):** the only actual pcap file attachment in the hub — `fingerprint.zip` → `fingerprint.pcap` (314,686 B, classic pcap **linktype 249 = USBPCAP**, Windows USBPcap enrollment with 7,753-byte image packets). Downloaded/extracted to `raw/dump/attachments/fingerprint_5125/fingerprint.pcap`. **Contains real finger images — biometric-sensitive; local characterization only, do not commit.**
- **#82 (55a2):** `55a2-empty-frame-configA.txt` (28,512 B hex of the Windows config A / empty-frame data; downloaded) plus detailed frame-layout findings (14,256-byte frames, ≈51×138 stacked image, noise ±4 vs signal 60–150, config at `wbdi.dll 0x1b0c90`, first byte model select 0x30→GF3206). "Images attached" are described but only the txt is present as a link in the API data.
- **#20 (5125):** white-box/PSK reverse engineering with two gists (jenujari firmware carver + Unicorn wrap harness; H3xano provisioning scripts) and register baselines.
- **#61 (5125):** inline read-only vectors: reg `0x0000`→`a2 04 25 00`, `0x0082`→`80 28`, `0x0220`→`88 0b`; firmware `GF_ST411SEC_APP_12109.bin` 75,032 B CRC `0x5a7e0d1d`; healthy PSK-state bytes `01 02 35 00…` vs bricked `01 09 33 00…`.
- **#72/#73/#75/#76 (533c):** `#75` (nikicat, OPEN) adds `driver_53xc.py` (+316), `identifier.py`, `recon.py`; in-thread vectors: chip ID `0x220ca1`, **14,334 B encrypted → 14,260 B plain**, 108×88 12-bit; `#72` gives register `0c a1 00 22` and ACK-order quirks; `daemonhorn`'s comments add the gain sweep (`0x40,0x50,0x60,0x70,0x86,0xa0,0xc2`; `0x86` saturates on his unit, `0xc2` used for reference) and six `.rodata` config templates in `libfprint-tod-goodix-53xc-0.0.4.so`. `#76` (daemonhorn's competing PR, CLOSED) is cross-validated against #75.
- **#77 (5110 variant):** chip `a2052200`, **132×112 geometry**, oversized TLS records, dead hardware FDT; software FDT via mean drift (idle 0.0–0.1 %, finger 25–35 %).
- **#83 (5110 PSK):** `Goodix_Cache.bin` layout `[324-byte DPAPI blob][8-byte …]`; Windows config 256 B vs Linux 224 B; extra `0x94` command; usbmon Windows provisioning capture observations (no erase/flash).
- **#84/#79/#43 (5503):** firmware `GF3208_RTSEC_APP_10062`; twitu gist; multi-pack read `IndexError`; FDT-up threshold behavior.
- **#81 (521d):** concrete capture-parameter/threshold table (`0x022c` values, clear-frame params, stdev fixed-pattern 690 vs ridge 87, raw PGM outputs).
- **#3 (5117, merged 2021):** first image capture on 5117; one embedded screenshot `user-images.githubusercontent.com/11317711/132393102-….png`.
- **#12 (55b4):** two screenshots (GitHub asset IDs `67a41fe6-…`, `8171cb77-…`).
- **#66 (5301):** two attached `github-issue.md` exports (903 B each, downloaded).
- **#51:** pastebin `https://pastebin.com/7qJXXknM` (crcmod install context).
- **#53:** TheWeirdDev gist `goodix_55b4_nofw_0psk.py`.
- **#79:** twitu gist (5503 patched driver).
- **PR #65 (5f10):** `wb_pure.py` pure-Python white-box; **PR #37** functional 5503 driver; **PR #30/#33/#34** preprocessor; **PR #28** 53x5 dumper (firmware/OTP/USB-PID regions); **PR #9** SPI protocol; **PR #3** 5117 capture.

---

## 8. Other org repos and external/community work

### 8.1 `goodix-fp-linux-dev/goodix-wireshark`
Six Lua dissectors — `51x0.lua, 51x7.lua, 52xd.lua, 53x5.lua, 53xd.lua, 55x4.lua` + `general.lua` (plus a `goodix_message.lua` copy also exists locally at `/tmp/opencode/goodix_message.lua`, 19,887 B, matching tlambertz's 18,128 B dissector lineage). Useful as executable protocol documentation for golden frame parsing. One open issue (#1 split general dissector). No captures in repo.

### 8.2 `goodix-fp-linux-dev/goodix-firmware`
Committed firmware binaries + `CHECKSUMS`: `51x0/GF_ST411SEC_APP_12117.bin`, `51x7/GF_ST411SEC_APP_12109.bin`, `52xd/GFUSB_GM168SEC_APP_10019.bin`, `53x5/{5335,5385,5395}/GF5288_HTSEC_APP_10011/10020.bin` + `MILAN_HT_IAP_10009.bin`, `53xd/GF5298_GM168SEC_APP_13016.bin`, `5503/GF3208_RTSEC_APP_10062.bin`, `55x4/GF3268_RTSEC_APP_10041.bin`. Useful for firmware-header/CRC/string golden tests and emulation, not USB vectors.

### 8.3 `goodix-fp-linux-dev/goodix-ghidra`
Ghidra `.gzf` projects: `51x0/gfspi.dll.gzf`, `52x1/*`, `53x5/*` (WBDI enclave, engine, usbinterface, firmware), **`53xc/libfprint-tod-goodix-53xc-0.0.6.so.gzf`**, `55x4/*`. RE reference for white-box/PSK and config templates.

### 8.4 `goodix-fp-linux-dev/sigfm`
Matcher source (`cpp/compute.cpp`, `cpp/match.cpp`, `analysis.cpp`, `demo.cpp`). Issue **#4** contributes labeled-corpus score data for ELAN (genuine 549–5.4M vs impostor 0–7) and a UPEK 200-swipe study (SIGFM 138/150 genuine, 0/1350 false accepts vs Bozorth3) — useful threshold/decision characterization, no Goodix frames.

### 8.5 Key external repos (test/capture data)

| Repo | Why it matters for golden tests | Data/test assets |
|---|---|---|
| **tlambertz/goodix-fingerprint-reversing** | Original 27c6:55a2 RE (blog.th0m.as); the source mfat/PR#51 cite | **`pcaps/` 8 pcapng** (`fingerprint-wbdi-dump.pcapng` 784 KB; `usbsniff-setup-1.pcapng` 325 KB; `…write-0-psk.pcapng` 77 KB; `…single-scan.pcapng` 27 KB; `…hello-unlock.pcapng` 25 KB; `…connect_and_single_helloscan.pcapng` 86 KB; `…connect-old-win-again.pcapng` 74 KB; `…new-windows-first-connect.pcapng` 65 KB), **`logs/` ~5 MB** (`1_wbdi_enroll.log`, `2/3_wbdi_singleunlock*.log`, `4/5/6/7_tls_init*.log`, `8_set_psk.log`), `capture.py` (contains FW string, zero PSK, 96-B WB, `PMK_HASH=81b8ff49…`, 56×176 geometry), `wireshark-dissector/goodix_message.lua`, 3 WBDI patches. Pcaps are linktype 220 (verified on the smallest). |
| **daemonhorn/goodix-533c-re** | Parent project of PR #40 | `tests/goodix533c/capture.pcapng` + `device` + README; `capture_golden_session.py`, `capture_fixture_session.py`, `capture_image_533c.py`, `debug_gain_sweep.py`; `tools/decode_capture.py`, `parse_capture.py`, `recapture_fixture_dumpcap.sh`; `findings/` (PSK white-box, image capture, VM capture, device-config checksum, dims/inventory, Ghidra PSK decompile); `vendor/goodix-fp-dump-nikicat`; `write_psk_533c*.py`. |
| **TheWeirdDev/libfprint-goodix55b4-milan** (local clone `/tmp/opencode/weirddev-milan`; ★20) | Most mature Goodix TLS unit-test suite | 14 C tests (`goodixtls`, `goodixtls-debug`, `goodix-proto`, `goodix-cmd`, `55b4-{calib,baseline,firmware,secrets,outcome,state,study,writer,dataset,milan-match,milan-engine}`), `tests/fixtures/27c6-55a4.umockdev` (sysfs only, no pcap), Python `test_integrate.py`, `test_probe_55x4.py`, `test_usb_ids.py`; `tools/capture_dataset_55b4.py` + `gx_tls.py`; `docs/FDT-55b4.md`; meson `dataset` option (`GOODIX55B4_DATASET`). Real `.raw` frames are deliberately out-of-tree. |
| **mfat/goodix-55a2-linux** (and fork `theunreal89/goodix-55a2-linux`, local `/tmp/opencode/55a2-linux`) | TOD bridge + Python golden config test | `tests/test_config.py` (**two real OTPs → expected tcode/diff + full expected 256-B config**), `tests/test_touch.py` (fake-sensor state/baseline); `bridge/goodix55a2-bridge.py`. |
| **mrcook1e-ai/goodix-gm168sec** | 589a/GM168 PSK recovery | `tests/test-goodix-gm168-psk-recovery.c` (**1,678 lines**: zero-PSK SHA `66687aad…`, pinned white-box KATs, 324-byte DPAPI `Goodix_Cache` builder/parser, provider GUID `d08c9ddf-…`), `tests/test_timeouts.c`, `docs/TESTING.md`. |
| **huntervcx/Dell-Inspiron-7501-…** | 538d driver + tests | `src/tests/goodix53xd/{test-goodix-proto.c,test-goodix53xd.c,test-sigfm-decision.c,test-sigfm.cpp,meson.build}`, `docs/TESTING.md`, CI + `tools/run-tests.sh`. Synthetic-only; exhaustive OTP-byte/config-checksum/frame-encode/FDT tests. |
| **daemonhorn/goodix53x5-libfprint** | 53x5 crypto/image | `tests/test_goodix53x5_crypto.c` (**GEA keystream KAT**: key `DEADBEEF…`, golden keystream `01 08 0f 16…`/cipher `97 cc 5e 4d…`), `test_sigfm_extract.cpp`, `test_sigfm_match.cpp`, `tests/shim/drivers_api.h`. |
| **GodsQuantum/Huawei-Matebook-13-Linux** | SPI GXFP51A0 (adjacent transport) | `fingerprint/research/tests/` (~40 files incl `test_factory_pmk.c`, `test_goodix_tls_gcm.c`, `test_capture_recipe.c`, `test_sigfm_mask_equivalence.c`, Python QA), `driver/goodix51a0/gx51_factory_pmk.{c,h}` (48-B PMK, 16-B salt, 256-B body), `docs/HARDWARE_TRIALS.csv` (14 KB). |
| **Rockytkg/goodix-linux-27c6-5125** | Independent 5125/5135 stack | `tests/{test_frame.c,test_capture.c,test_imgproc.c,test_geometry.cpp}` (CRC32-MPEG2 KAT, frame parser, resample, image signal), `firmware/st411sec_app.bin` committed. |
| **buxel/libfprint-27c6-5110** | 5110/5130 analysis + benchmarking | `analysis/18-driver-test-suite-analysis.md` (prior test-strategy work), `14-testing-and-benchmarking-strategy.md`, `10-nbis-viability-test.md`, Windows disasm (`gf_seal_data`, `gf_unseal_data`, `production_get_host_psk_data`, `data_tables.txt`), `tools/benchmark/capture-corpus.sh` (writes local corpus via `FP_SAVE_RAW`), `tools/scripts/analyze-capture.py`, NBIS benchmark C. No corpus committed. |
| **sorcnr/goodix-27c6-5130-linux** | 5130 guide | `patches/goodixtls511-add-5130.patch`, `scripts/extract_firmware.py`, `scripts/provision_iap_psk.py`, README with hashes/CRCs. |
| **Space-Dev0/goodix-fingerprint-drivers** | 581a Python tooling | `tools/capture_581a_live.py`, `interactive_capture_581a.py`, `capture_finger_xiaomi.py`, `handshake_581a.py`, `provision_psk_581a.py`, `test_{psk,tls_handshake,sensor_init,fdt_touch}.py`, `tests/test_diagnose_581a.py`, 6 docs. |
| **tkhs101/libfprint-goodix-5117** | GnuTLS port + tests | `patches/0004-goodixtls-tests-for-the-image-pipeline.patch` adds **`tests/test-goodix5xx-image.c`** (plus meson); `tools/goodix-dump-view`. |
| **Raphael-Bely/goodix-5117-driver** | From-scratch C | `tests/{test_protocol,test_image,test_match,test_session}.c`, `tools/{fwdump,sample,capture}.c`. |
| **hellqvio86/goodix-533c-driver** | Rust 533c | `tests/{scripted_capture.rs,mock_transport.rs,c_integration.c,mock_fprint/test_lifecycle.c}`. |
| **Ravira43/libfprint**, **vyrm1n/libfprint-goodix-55a2** (local `/tmp/opencode/vyrm1n-55a2`), **TheWeirdDev/libfprint**, **ElvinStarry/libfprint** (local `/tmp/opencode/elvin-starry-libfprint`) | goodixtls multi-device forks | `libfprint/drivers/goodixtls/goodix55x4.c/.h` etc.; only the generic SIGFM `tests.cpp`/`tests-embedded.hpp`; ElvinStarry `new` branch carries `tests/test-goodix55a2.c` (same lineage as PR #51). No Goodix pcaps. |
| **0x00002a/libfprint-sigfm**, **BaptistePignier/libfprint** (`goodix53xd-sigfm`), **W3D3/libfprint** (`goodix53x5-driver`), **gilberg-vrn/libfprint** (`goodix5f10-sigfm`), **carminezac/libfprint-goodix**, **gulp/libfprint** | Fork branches behind the org PRs | Branch-specific work; data already reflected in PR file lists. |
| **sergiomelas/libfprint-goodix-multimodel** (11 readers), **GuNanOvO/goodix-55x4-linux**, **Sbenazar/goodix-5f10-{libfprint,psk}**, **WillNigel23/goodix-5110-linux**, **zmievsa/zephyrus-goodix521d**, **mudoker/libfprint-goodix-521d**, **legolabs/gx533c**, **danieledisint/libfprint-goodixtls511**, **lutfor183/**, **Suryavamsi53/**, **gj2908/** | Wider 2026 ecosystem | Mostly installers/ports; no committed Goodix captures found in tree scans (sergiomelas bundles `goodix-fp-dump.zip` + a `.deb`). Re-scan these if the unification expands device coverage. |

**Sponsors named in the task:** `markusressel` has no Goodix-named repo under his personal account (work was sponsored into the org); `PJungkamp/yoga9-linux` contains no Goodix/capture files in its tree (the dump#59 Yoga 9 lead did not yield public captures).

**Pre-existing local clones (read-only, already on this machine):**
- `/tmp/opencode/community-pr` — `SugeethJSA/libfprint` clone; branches `goodix55a2-standalone`, `goodix-tls-unification`, `master`; remotes include `0x00002a/libfprint-sigfm`, `goodix-fp-linux-dev/{goodixtls,sigfm}`. **Protected — do not modify.**
- `/tmp/opencode/vyrm1n-55a2` — `vyrm1n/libfprint-goodix-55a2` (goodixtls + 55x4 + SIGFM).
- `/tmp/opencode/weirddev-milan` — TheWeirdDev 55b4 Milan suite (§8.5).
- `/tmp/opencode/elvin-starry-libfprint` — ElvinStarry fork, branches `new`/`cali_image`/`master`.
- `/tmp/opencode/55a2-linux` — theunreal89/mfat TOD bridge.
- Note: the many `*.pgm/*.png/*.bin/*.log` loose files directly in `/tmp/opencode/` are **our own session artifacts**, not community contributions, and should not be attributed as public test data.

---

## 9. TEST DATA / DUMPS FOUND (exact locations and formats)

### 9.1 Committed inside org libfprint PRs (downloaded copies in `raw/pr_files/`)
| PR | Path in PR head | Format / size | What it is |
|---|---|---|---|
| #40 | `tests/goodix533c/custom.pcapng` | pcapng / 26,920 B / linktype 220 | Finger-**absent** full session through one encrypted reference frame; public zero PSK. Local: `raw/pr_files/pr40__tests__goodix533c__custom.pcapng`. Decoded transcript: `raw/goodix533c_pcap_transcript.txt`. |
| #40 | `tests/goodix533c/device` | umockdev text / 9,217 B | sysfs/udev descriptor for 27c6:533c bus3 dev6. |
| #40 | `tests/goodix533c/custom.py` | Python / 3,898 B | Discovery + feature-flag assertions. |
| #40 | `tests/goodix533c/README.md` | Markdown / 13,647 B | Capture provenance + TLS replay limitation. |
| #40 | `libfprint/drivers/goodix533c/capture_test.c` | C / 6,439 B | Hardware capture→PGM harness (not a replay test). |
| #40 | `sigfm/tests/test_sigfm_roundtrip.cpp` | C++ / 7,452 B | Synthetic SIGFM round-trip KAT. |
| #48 | `tests/test-goodix581a-frame-layout.c` | C / 10,000 B | **Two real 64-B OTP vectors + expected decode/checksum** inline. |
| #51 | `tests/test-goodix55a2.c` | C / 21,209 B | Synthetic protocol/image/PSK vectors; optional `frame_390.*` fixture hook (files absent). |
| #12/#34/#41/#49 | `libfprint/sigfm/tests.cpp`, `tests-embedded.hpp` | C++ + 404,234 B header | doctest suite + one embedded 256×256 8-bit image `capture_aes3500`. |
| #27/#26/#21/#9/#11 | `tests/goodixmoc/custom.pcapng` (73,120 B in #27), `custom.py`, `device`, `custom.ioctl` | umockdev | **MoC** reference harness only. |

### 9.2 GitHub user-attachment files (org libfprint issues/PRs)
All downloaded under `raw/attachments/`:
- PR #48 (Lakomka2204): `https://github.com/user-attachments/files/34966663/capture-full.log` (17,392 B, libfprint debug log of 581a open/activate/`0x20` timeout), `…/34966664/fprintd.log` (19,390 B), `…/34966666/os.txt` (632 B, Mint 22.3 / kernel 6.14 / Ryzen 5700U / RedmiBook), `…/34966667/usb.txt` (2,041 B, full `lsusb -v` 27c6:581a: EP1 OUT 0x01, EP3 IN 0x83, 64-B bulk).
- PR #48: `…/35231742/fprintd2.log` (21,833 B); `…/35938551/gm168-fprintd-journal.txt` (mixmaker, 21,906 B, GM168 activation/capture-timeout journal).
- Issue #28: `https://github.com/user-attachments/assets/b590df43-7cbe-4e06-bc65-0431d3bf71ce` — 1280×640 PNG fingerprint screenshot (biometric).

### 9.3 Attachments in `goodix-fp-dump` (downloaded under `raw/dump/attachments/`)
- **#63:** `https://github.com/user-attachments/files/27089978/fingerprint.zip` → `fingerprint.pcap` (314,686 B, **USBPCAP linktype 249**, Windows enrollment, real finger images).
- **#82:** `https://github.com/user-attachments/files/33291691/55a2-empty-frame-configA.txt` (28,512 B; length-prefixed hex config/empty-frame blob).
- **#66:** `…/28755600/github-issue.md`, `…/28755685/github-issue.md` (903 B each).
- **#12:** screenshots `https://github.com/goodix-fp-linux-dev/goodix-fp-dump/assets/113616514/67a41fe6-4642-4f73-8843-4a6f0bbac32b` and `…/8171cb77-1fb7-4ccf-8e54-2878c390bf28`.
- **#3:** `https://user-images.githubusercontent.com/11317711/132393102-76979d9c-13ad-4258-9f7f-3090998f4d7f.png`.

### 9.4 Gists / pastebin
- jenujari (5125 firmware carver + Unicorn white-box harness + flasher): `https://gist.github.com/jenujari/5798494ff5ae7bc7be22a1f7ffcbfd78`
- H3xano (5125 white-box wrap/provisioning): `https://gist.github.com/H3xano/e9488cffc52348dda4265a3b2d053813`
- twitu (5503 patched driver): `https://gist.github.com/twitu/baf65d454cf5ddadbdfeef480c6e618c`
- TheWeirdDev (`goodix_55b4_nofw_0psk.py`): `https://gist.github.com/TheWeirdDev/b702d5c90c87c88d1ab54d1de80d7d56`
- d-k-bo (55b4 install gist, referenced from PR #34 docs): `https://gist.github.com/d-k-bo/15e53eab53e2845e97746f5f8661b224`
- pastebin (crcmod): `https://pastebin.com/7qJXXknM`

### 9.5 External-repo binary captures / corpora
- **tlambertz pcaps + logs** (§8.5) — the largest public 55a2 capture set; raw base `https://raw.githubusercontent.com/tlambertz/goodix-fingerprint-reversing/main/` (`pcaps/…`, `logs/…`). Smallest pcap copied to `raw/ext/tlambertz_single-scan.pcapng`.
- **daemonhorn `goodix-533c-re`:** `tests/goodix533c/capture.pcapng` (original pre-relabel capture) and capture scripts.
- No other external repo scanned commits `.pcap`/`.raw`/`.pgm` corpora; the common pattern is **capture-tool + env-gated dataset** (weirddev `GOODIX55B4_DATASET`, buxel `FP_SAVE_RAW`, PR#51 `GOODIX55A2_FIXTURE_DIR`, PR#48 `GOODIX_581A_DUMP_DIR`).

### 9.6 Inline hex vectors already in issues/PRs (no download needed)
- PR #48: two full 64-byte OTP arrays + expected DAC/checksum (§10.3).
- PR #51: command `a0 06 00 a6 a8 03 00 00 00 ff`; reply `a0 1b 00 bb a8 18 00 "GF3206_RTSEC_APP_10056" 00 17`; ACKs `…b0 03 00 a8 01 4e / 03 4c / 02 4d`; image reply `b2 0c 00 be 00 20 0a 00 … aa bb cc`.
- dump#61/#72/#75/#77/#83 and issue#33: register/OTP/PSK/firmware vectors (§7).
- `raw/goodix533c_pcap_transcript.txt`: full decoded bulk transcript (45 packets, hex+ASCII).

---

## 10. CHARACTERIZATION TEST OPPORTUNITIES (golden tests without hardware)

### 10.1 What is realistically pinnable
The community data is strong for **framing, OTP/config, PSK/hash, frame unpack, calibration, FDT encoding, and template serialization**, and weak for **finger-present image/matcher numeric golden output** (privacy + OpenCV/SIFT version drift). Recommended layering:

1. **Pure-function golden tests** from inline vectors (no crypto randomness).
2. **Scoped umockdev replay that stops before TLS** (the PR #40 README explicitly validates this path through `request_tls_connection`).
3. **Decoded-frame golden corpus stored locally/CI-secret** (finger-absent frames are safe; finger frames never committed), produced by decrypting captures with the public zero PSK + handshake randoms (nikicat's PR #75 derives session keys in-process; `tools/extract_psk.py` and tlambertz logs help).
4. **TLS layer tested with a deterministic/mock crypto backend** or fixed PRNG/ECDHE hook (buxel analysis §18 recommends an `FP_DEVICE_EMULATION` fixed-random hook) — otherwise pcap replay past ClientHello is structurally impossible.

### 10.2 Function-by-function opportunity matrix

| Component / function | Best public vector source | Data format | Golden feasibility |
|---|---|---|---|
| Endpoint selection `select_bulk_endpoints` | PR#51 test (3 endpoint sets) | inline bytes | **High** — exact expected IN/OUT + ambiguous-error case already written. |
| Command builder `build_command` | PR#51 expected 10-byte prefix + 64-B zero pad | inline hex | **High**. |
| Command/reply/ACK parsers `parse_command_reply`, `parse_command_ack`, `parse_image_reply` | PR#51 vectors; 533c transcript packets #3/#4/#9/#10/#12/#13; huntervcx `test-goodix-proto.c`; weirddev `test-goodix-proto.c`/`test-goodix-cmd.c` | inline hex + pcap | **High** — include malformed-byte/error cases already enumerated. |
| Message pack/encode/decode + checksum (`goodix_proto`, flags `a0/b0/b2`, length LE) | huntervcx 462-line proto test (roundtrip, truncation, 70000-byte guard); weirddev proto/cmd; 533c transcript | C arrays + pcap | **High** — cross-driver convergence target for the unified core. |
| CRC32-MPEG2 | Rockytkg `test_capture.c` KAT `"123456789"→0x0376e6e7`; firmware CRCs in dump#61/issue#33 | scalar KAT | **High**. |
| 12-bit frame unpack + wire geometry | PR#51 `test_unpack_frame` (synthetic 176×54, pinned pixels `[W+1]=1390`, `[2W+1]=1842`, padding bytes 0xa5/0x5a ignored); weirddev `IMAGE_BYTES=108*88/4*6+4=14260`; PR#48 index formula; dump#75 14,334→14,260 | synthetic + formula | **High** for unpack/transpose; real encrypted frame needs TLS decrypt. |
| Stream→image index / transpose (581a column-major) | PR#48 `goodix_581a_stream_to_image_index` asserts (0→0, 1→W, 63→63W, 64→1, 5119→last) | inline | **High**. |
| OTP decode (FT/MT/fallback, CRC repair) | **PR#48 two real 64-B OTPs** (§10.3); mfat two OTPs; 533c OTP from pcap; dump#61/#72 | 64-byte hex | **Very high** — expected DAC/tcode/diff/fdt-offset already specified. |
| OTP→config patch + config checksum | PR#48 expected checksums `0x74a1` (FT) / `0x74a4` (MT), byte asserts at 0xc7/0xc8/254/255; **mfat full 256-B expected config**; weirddev 256-B `CONFIG`; 55a2 `configA` txt | 256-B blob | **Very high** — direct byte-for-byte golden. |
| FDT down/up payload build + event parse | PR#48 payload arrays + DAC byte placement; huntervcx FDT tests; weirddev `docs/FDT-55b4.md` rules (`down=baseline>>1`, `up=pressed>>1+20`); 533c `0x36` reply | inline + pcap | **High**. |
| Calibration median / stability / flat-field | PR#51 `test_calibration_and_flat_field`, `test_cached_calibration_validation` (numeric offsets, expected baseline 2801+…, corrected=51); weirddev calib/baseline tests | synthetic arrays | **High**. |
| Contrast normalize / crop / stripe MAD / edge-to-edge assembly | PR#51 `test_normalize`, `test_swipe_assembly` (13 stripes, 168×48 crop, delta_y=48) | synthetic | **High**. |
| Gain/AGC selection | dump#75 gain sweep table + PR#40 gain `0xc2` notes | comment data | **Medium** — encode as table-driven policy test. |
| Image signal/quality/resample | Rockytkg `test_imgproc.c`/`test_capture.c` | synthetic | **Medium-High**. |
| PSK file load/select + zero fallback | PR#51 `test_psk_load_and_select`; weirddev secrets test (`00..1f`/`a0..bf` hex); mrcook suite | temp files | **High**. |
| PSK/PMK hash + white-box wrap | constants (§10.4); mrcook pinned KATs; gists (jenujari/H3xano); `wb_pure.py`; PR#34 `whitebox_*.py`; 96-B WB blob | hex KAT | **High for hash/KAT**; white-box algorithm needs the gist/`wb_pure.py` port. |
| DPAPI `Goodix_Cache.bin` parse/build | mrcook 324-byte record test; dump#83 layout `[324 DPAPI][8]` | synthetic blob | **High**. |
| TLS-PSK handshake framing / identity | 533c pcap packets #19–26 (ClientHello/ServerHello/`Client_identity`/CCS); tlambertz `4_tls_init.log`/`7_tls_init_verbose.log`/`8_set_psk.log` | pcap + text logs | **Medium** — parse/assert fields; full byte replay blocked by randomness (§11). |
| SIGFM extract/serialize/deserialize/match | `sigfm/tests.cpp` (binary roundtrips + `capture_aes3500`); PR#40 roundtrip; huntervcx decision tests; weirddev milan engine/match; issue#4 score bands | embedded image + synthetic | **High for serialization/roundtrip**; numeric keypoint/score goldens are OpenCV-version-sensitive — pin OpenCV or use tolerance/range assertions. |
| Device-ID/hwdb/USB binding | PR#51 hwdb change; weirddev `test_usb_ids.py` + `27c6-55a4.umockdev`; PR#40 `device` | umockdev | **High**. |
| End-to-end umockdev open/enroll/verify | PR#40 pcap (pre-TLS only); goodixmoc custom.py as workflow template | pcap+py | **Low for full open** until deterministic TLS; **High for scoped pre-TLS open**. |

### 10.3 Ready-to-use real OTP/config vectors (from PR #48, already licensed in the PR)
- **FT OTP (64 B):** `4e523050542e0000 197f69ac76db9c09 08a370ea00002b00 0000000c f0000000 00000000 990056f0 0c1dfa05 00fa8780 88858780 8885ea15 996656a9 223f2b44` → expected DAC `87 80 88 85`, tcode `0x100`, diff `0x19`, config checksum `0x74a1`.
- **MT-only OTP (64 B):** `00…(16 zero)… 0000000000005900 0000000c00000000 0000000000000000 0000000000000000 0435f906 00f98b85 8c87000000000000 000000000000005d` → DAC `8b 85 8c 87`, diff `0x16`, checksum `0x74a4`, `cfg[0xc7]=0x80 cfg[0xc8]=0x16 cfg[254]=0xa4 cfg[255]=0x74`.
- **mfat/tlambertz OTP:** `0a268766d230f41b68e208d5020402948e00aa690c9cf90601000000c0bfd034` → `(tcode 0x100, diff 0x16)` with a full expected config in `raw/ext/mfat_test_config.py`; **ThinkBook OTP** `0a072666d210f90f2812d85a0204fc8c8e00a5690994fa0500000000c06bf722` → diff `0x19`, only config byte `0xc8` (+checksum) differs.

### 10.4 The three PSK "hash" constants — do not merge blindly
| Constant | Verified meaning / context | Where observed |
|---|---|---|
| `66687aadf862bd776c8fc18b8e9f8e20089714856ee233b3902a591d0d5f2925` | **SHA-256 of 32 zero bytes** | 533c pcap TLV `0xbb02` reply (packet #7, prefixed by status `00`); mrcook `ZERO_PSK_HASH_HEX` for GM168 |
| `ba1a86037c1d3c71c3af344955bd69a9a9861d9e911fa24985b677e8dbd72d43` | **SHA-256 of the 96-byte white-box blob** `ec35ae3a…756c5` (verified here) | issue #33 (5130/HC460 "PSK_WHITE_BOX hash"); the same 96-B blob is in tlambertz `capture.py`, PR#51 `goodix55a2_device.py`, weirddev `capture_dataset_55b4.py` |
| `81b8ff490612022a121a9449ee3aad2792f32b9f3141182cd01019945ee50361` | RTSEC/55x4/55a2 family **PMK-hash constant for the zero PSK** (the value `goodix55a2_zero_psk_hash()`/`goodix55b4_zero_psk_hash` expect from TLV `0xbb020007`); not plain SHA-256(zero) | PR#51, weirddev, tlambertz `PMK_HASH`, mfat bridge |

This family divergence (GM168 returns a plain PSK digest; RTSEC/MilanG returns a wrapped PMK hash; HC460 provisioning references the white-box blob digest) is exactly the kind of thing the unified TLS core must model per-family and pin with golden tests.

### 10.5 Ready-made test code to port/consolidate
- PR #51 `tests/test-goodix55a2.c` → framing/PSK/calibration/image helpers.
- PR #48 `test-goodix581a-frame-layout.c` → OTP/config/geometry.
- PR #40 `tests/goodix533c/` → umockdev scaffold + pcap + README playbook.
- weirddev `tests/test-goodix-proto.c`, `test-goodix-cmd.c`, `test-goodix55b4-{secrets,calib,baseline,state,outcome,writer}.c` → broad protocol/policy coverage (note: their driver is a separate modular codebase, so tests target renamed symbols).
- huntervcx `test-goodix-proto.c`/`test-goodix53xd.c` → OTP exhaustive + frame encoder.
- mrcook PSK/DPAPI suite; daemonhorn GEA KAT; Rockytkg CRC; tkhs101 `test-goodix5xx-image.c` patch.

---

## 11. Constraints and risks for golden-test construction

1. **TLS nondeterminism (the central blocker):** the driver embeds a TLS server (`SSL_accept`) with fresh randoms/ECDHE, so recorded OUT bytes never match. PR #40 README proves the pcap is byte-perfect through `request_tls_connection` and fails at the handshake under umockdev. Options: (a) scoped pre-TLS replay; (b) deterministic RNG/key-exchange hook under `FP_DEVICE_EMULATION` (buxel analysis §18); (c) test the TLS/record layer with a mocked transport and fixed transcript; (d) decrypt the captured session offline and golden-test the decoded image/frame functions.
2. **Biometric privacy:** all-zero PSK is public for these families, so any finger-present image in a pcap is decryptable. PR #40 sets the policy (no finger-present `mcu_get_image` fixture, ever, without human review). The dump#63 Windows enrollment pcap and issue#28 screenshot are public but should be treated as sensitive local-only inputs.
3. **Kernel lockdown redaction:** `/sys/kernel/security/lockdown` confidentiality zeroes usbmon bulk-IN payloads even for root; the PR #40 README documents the VM/USB-passthrough workaround and the bus/device-address relabel requirement for umockdev.
4. **PSK secrecy:** PR #50's doc and PR #51's tools deliberately never commit a recovered per-unit PSK; tests use the public zero PSK and synthetic key files only.
5. **OpenCV/SIFT drift:** SIGFM keypoint counts/descriptors can vary across OpenCV versions; prefer serialization byte-stability (same version), self-match invariants, and score-range assertions over fixed cross-version numeric vectors. The embedded `capture_aes3500` gives a stable input but not stable cross-build keypoints.
6. **Duplicate/conflicting driver forks:** at least four goodixtls multi-device copies (org PR #50, Ravira43, vyrm1n, TheWeirdDev, carminezac) plus standalone lines (55a2, 533c, 53x5, 581a, gm168, 5125, 5117). Golden vectors should be extracted from captures/OTP rather than assumed identical across forks — e.g. the three PSK-hash conventions and the 55a2 vs 55x4 frame geometry differences (176×54 vs 108×88 vs 80×64 vs 132×112).

---

## 12. Recommended immediate test-build order

1. Import the **PR #48 OTP/config vectors** and **PR #51 framing/PSK/calibration vectors** into the unified core's unit tests (zero hardware, immediate).
2. Add the **533c pre-TLS umockdev test** (copy `device`+`custom.pcapng`+`custom.py`, stop after `request_tls_connection`) using the PR #40 README's exact syspath/bus assumptions.
3. Add the **CRC32, GEA keystream, PSK-hash/white-box, and DPAPI KATs** from Rockytkg/daemonhorn/mrcook (verify licenses; all are LGPL/GPL-compatible in the repos).
4. Build an **offline transcript→frame decoder** from `raw/goodix533c_pcap_transcript.txt` + nikicat PR#75 session-key derivation, to produce finger-absent decoded frame goldens.
5. Design the **deterministic-TLS test hook** before attempting full open/enroll/verify umockdev replays; keep finger corpora out of git.
6. Consolidate the duplicated OTP/config/checksum/frame-unpack implementations first — that is where the richest, already-public vectors give immediate regression coverage.

---

## 13. Raw evidence index (this research)

- `raw/prs.json`, `raw/issues.json` — full PR/issue list payloads.
- `raw/pr_<n>.json`, `raw/pr_<n>_files.json`, `raw/pr_<n>_comments.json`, `raw/pr_<n>_reviews.json`, `raw/pr_<n>_reviewcomments.json` — per-PR evidence (43 PRs).
- `raw/issue_<n>_comments.json` — issue threads.
- `raw/dump/issues.json`, `raw/dump/prs.json`, `raw/dump/comments/<n>.json` — goodix-fp-dump hub.
- `raw/pr_files/` — downloaded key source/test/doc files from PR heads (49 files).
- `raw/attachments/`, `raw/dump/attachments/` — downloaded GitHub attachments (logs, screenshot, 5125 pcap zip, 55a2 config).
- `raw/ext/` — files fetched from external repos (mfat config test, hunter/daemonhorn/mrcook/Rockytkg samples, tlambertz pcap).
- `raw/goodix533c_pcap_transcript.txt` — decoded 533c bulk transcript.
- `raw/file_manifest.tsv` — all 217 test/tool/doc file paths across every PR with their exact `raw_url`; `raw/all_urls.tsv` — all 59 unique URLs from bodies/comments; `raw/external_repo_scan.txt`, `raw/external_tests_scan.txt`, `raw/533c_re_tree.txt`, `raw/org_repos.txt` — external link/repo/tree scans.
- `raw/master_pr_rows.json`, `raw/pr_table.md`, `raw/issue_table.md` — generated tables.
