# Draft org issue — DO NOT POST until Sugeeth reviews

**Target:** `goodix-fp-linux-dev/libfprint` → Issues (or a Draft PR)
**Suggested title:**
`RFC: test-first consolidation of Goodix non-MoC (host-TLS/PSK) drivers into a shared core + device profiles`

---

## Body

### Summary

There are now many out-of-tree Goodix **match-on-host / host-TLS-PSK** drivers and PRs for overlapping silicon families (`5110/5117/5130`, `521d/52xd`, `532d/538d/533c/53x5`, `5503/55a2/55a4/55b4/5584`, `581a/589a`, `5e0a`, `5f10`), plus the older `goodixtls` branch and the Python `goodix-fp-dump` reference drivers. They duplicate the same framing/TLS/PSK/image code with per-device tweaks, and several open PRs each add a full private copy.

I'd like to propose consolidating them **test-first** into one shared `goodix-tls` protocol/image/PSK core with thin per-device profiles, and to coordinate the USB IDs and test/capture corpus in this org.

### What already exists (so we don't redo it)

- The `goodixtls` branch (`goodix.c`, `goodix_proto.c`, `goodixtls.c`, `goodix511.c`, `goodix55x4.c`) is structurally the right core+profile split. It is **code-revivable** against current libfprint: sources pass strict checks with one fork-only field (`FpImageDeviceClass.algorithm`), and a throwaway tree builds. Branch-level rebase is not attractive (168 ahead / 23 behind, unvalidated profiles, older TLS pump).
- PR #51 adds a hardware-validated `goodix55a2` (GF3206/27c6:55a2) with a fail-closed PSK model, a compiled C PSK tool, and consent-gated in-driver recovery.
- Test assets already in the ecosystem:
  - PR #40 `goodix533c` pre-TLS umockdev fixture + README explaining the TLS-replay limit;
  - PR #48 `goodix581a` real OTP→checksum unit vectors;
  - `buxel/libfprint goodixtls-upstream-mr` → `tests/goodixtls511/custom.pcapng` (1196 packets, deterministic-emulation setup);
  - tlambertz's eight 55a2 pcapngs (incl. PSK-write), the finger-free issue #82 55a2 empty frame, TheWeirdDev 55b4 C tests + 55a4 umockdev fixture, and several OTP/CRC/PSK-KAT suites.

### Proposal

1. **Shared core:** `goodix_tls_proto` (0xA0 pack/proto, checksums, ACK bits, chunking), `goodix_tls_psk` (per-family PMK constants, TLV `0xbb02000x`, key/consent policy, KDFs), `goodix_tls_session` (OpenSSL PSK pump over GUsb), `goodix_tls_image` (12-bit unpack/transpose, crop/contrast/MAD/edge-to-edge assembly), `goodix_tls_calib` (OTP/CRC, median baseline, stability).
2. **Profiles:** one descriptor per PID family (geometry, packed size, config/FDT blobs, LED, quirks, threshold, PSK family, enroll stages). Each PID is owned exactly once — notably `27c6:55a2` is currently claimed by both the PR #51 driver and the `goodix55x4` profile.
3. **Tests before merge:**
   - Layer 0 pure golden/KAT tests (framing/checksum/ACK, TLV, unpack/transpose, calibration, PSK/KDF) — no hardware;
   - Layer 1 **pre-TLS** umockdev replay (a full swipe pcap cannot replay through the TLS handshake because the host generates a fresh ServerHello random; the 533c approach replays the deterministic setup sequence);
   - Layer 2 in-process TLS loopback (memory BIO + local PSK server, as in the 55b4 tests);
   - Layer 3 local hardware captures — **no finger-present frames committed**, because the zero PSK is public and the captures are decryptable biometric data. Synthetic / empty-sensor / pre-TLS data only.

### First concrete step (already done on a branch)

On my fork branch `goodix-tls-unification` (based on PR #51) I have:

- a design doc + full research reports (PR/issue inventory, device/dump matrix, `goodixtls` revival analysis, umockdev runbook) under `docs/goodix-tls-unification/`;
- the `goodix55a2` unit suite expanded **12 → 24 cases**, all passing on libfprint 1.94.5 and 1.94.100, including a **cross-implementation equivalence test** that compiles the community `goodix_proto.c` encoder verbatim and asserts byte-identical packets to the PR #51 encoder over 96 randomized payloads + known vectors.

Branch: https://github.com/SugeethJSA/libfprint/tree/goodix-tls-unification

### Questions for maintainers / device owners

1. Preferred end state: one `goodix-tls` driver with profiles, or a shared helper library + per-family drivers?
2. Who should own the overlapping `27c6:55a2` ID between PR #51 and the `goodixtls55x4`/PR #50 lineage?
3. Can synthetic/empty-frame fixtures and pre-TLS pcaps live in-tree given the zero-PSK/decryptability caveat?
4. Is a test-only deterministic-TLS/RNG hook acceptable, or should TLS stay covered by in-process loopback tests?
5. Who can contribute a **pre-TLS umockdev capture** (or raw usbmon + `device` record) for 5110/5117, 533c/53x5, 5503, 55a4/55b4, 581a? A short runbook is in the branch research doc.

Happy to turn this into a draft PR of the core extraction once the direction is agreed, and to keep PR #51 as the small, reviewable 55a2 delivery in the meantime.
