# 04 — Adding a umockdev hardware-replay test for Goodix 55a2 (27c6:55a2)

Scope: libfprint 1.94.5 tree `/tmp/opencode/community-pr` (branch currently
checked out is `goodix-tls-unification`; the task brief called it
`goodix55a2-standalone`), compared with `/home/sugeethjsa/libfprint-v1.94.100`.
Nothing in the repos was modified and nothing was installed or captured while
writing this. All machine facts below were gathered with read-only commands.

---

## 0. TL;DR for the milestone

- The umockdev **capture-replay pipeline is fully understood and the machine is
  almost ready to record**: device is at USB bus `003`, dev `008`, sysfs
  `…/usb3/3-7`; kernel lockdown is `[none]` (so usbmon keeps bulk-IN payloads);
  `/dev/usbmon3` exists; fprintd is currently stopped. Missing only:
  `umockdev` and `wireshark-cli` (`tshark`).
- **A full `capture.pcapng` replay of this driver will NOT pass today.** The
  driver terminates a **TLS-PSK 1.2 handshake as the TLS server** inside
  `open_sync()`. pcap replay is a dumb, purely in-order playback of recorded
  USB bytes; the host OpenSSL server generates a fresh ServerHello random every
  run, so the replayed (fixed) client flight and encrypted image records were
  keyed to a different session and fail decryption/MAC. There is no
  `FP_DEVICE_EMULATION`/RNG hook in `goodix55a2`. A sibling Goodix TLS effort
  (`goodix533c`, in `findings/clones/goodix-533c-re/NOTES.md`) independently hit
  the exact same structural wall.
- **What is mergeable now without hardware**: extend the pure unit test
  `tests/test-goodix55a2.c` (12 tests already, 11 pass + 1 fixture-skip in the
  existing build). **What can be made green in CI after one hardware recording
  session**: a *discovery/feature-flag* `custom.py` + `custom.pcapng` +
  `device` test that never calls `open_sync()` (the 533c project shipped this
  exact scope). A full swipe `capture` test should be recorded and kept as
  research/future work, not added to `drivers_tests` expecting green.

---

## 1. The umockdev test pipeline, file by file

### 1.1 Components and where they come from

| Piece | Path in 1.94.5 tree | Role |
|---|---|---|
| Recorder helper template | `tests/create-driver-test.py.in` | Configured by meson into `build/tests/create-driver-test.py` (only when `-Dintrospection=enabled`; **it is enabled in the existing build**). Run as **root from the build dir** to record a new device. |
| Capture script | `tests/capture.py` | Runs on real hardware during recording: `FPrint.Context` → first device → asserts image-device features → `open_sync()` → `capture_sync(True)` → writes a PNG. Also runs **under umockdev replay** to reproduce the capture in CI. |
| Replay runner | `tests/umockdev-test.py` | The actual meson test entry point. Locates `device`/pcap/ioctl artifacts, builds a `umockdev-run` command, runs `capture.py` and/or `custom.py` inside it, compares PNGs. |
| Meson wiring | `tests/meson.build` lines 24-43 (`drivers_tests` list), 54-141 (umockdev block), 151-213 (pure unit tests) | Registers one meson test per driver dir. |
| Test script for MOC/rich flows | `tests/goodixmoc/custom.py` (+ `custom.pcapng`, `device`) | Example of a `custom` test. |
| Swipe image-driver template | `tests/aes2501/` (`device`, `capture.pcapng`, `capture.png`) | AES2501 is explicitly a **swipe** sensor (`aes2501.c:873 scan_type = FP_SCAN_TYPE_SWIPE`) — closest structural analog to 55a2. |

There is **no meson subproject/wrap for umockdev** (`subprojects/` does not
exist) and **no `tests/driver.test.in` in the 1.94.5 tree**.
`find_program('umockdev-test.py')` at `tests/meson.build:63` resolves to the
in-tree script because Meson also searches the directory of the current
`meson.build`. `driver.test.in` exists only in the newer 1.94.100 tree
(`/home/sugeethjsa/libfprint-v1.94.100/tests/driver.test.in`); it is a 5-line
installed-tests wrapper and does not affect build-tree `meson test`.

`umockdev-test.py` is **not installed system-wide** on this machine; the meson
test always uses the in-tree copy. The external binaries it shells out to are
`umockdev-run` (replay) and, at record time, `umockdev-record` + `tshark`.

### 1.2 The artifacts in a test directory

A driver test directory is `tests/<driver-name>/` (optionally
`tests/<driver>-<variant>/`). It contains:

1. **`device`** — yes, raw `umockdev-record /dev/bus/usb/BBB/DDD` output.
   Example from `tests/goodixmoc/device`:
   ```
   P: /devices/pci0000:00/0000:00:14.0/usb1/1-3
   N: bus/usb/001/023=12010002EF...<hex USB descriptor blob>...
   E: DEVNAME=/dev/bus/usb/001/023
   E: PRODUCT=27c6/6496/100
   ...
   ```
   - `P:` = sysfs path; `N:` = fake devnode + binary device/configuration
     descriptors; `E:` = udev properties (VID/PID, serial, bus/dev numbers).
   - Always required. The runner globs `device` and `device-*`
     (`umockdev-test.py:63`).

2. **`capture.pcapng`** — the filtered `tshark`/usbmon recording of **one
   `capture.py` run** (one swipe/press gesture). The runner prefers pcapng:
   `get_umockdev_runner("capture")` (`umockdev-test.py:59-94`) does:
   ```
   umockdev-run -d device \
       -p /sys<P:-path>=capture.pcapng \
       -- python3 <src>/tests/capture.py <tmp>/capture.png
   ```
   The `-p` key is `'/sys' + first_line[3:]` (i.e. the `P:` path with `/sys`
   prepended). umockdev then presents the fake USB device and replays the
   recorded URBs **purely in order** (upstream README: *“the pcap/usbmon based
   replay is purely in-order and supports control transfer replay”*).

3. **`capture.png`** — the **golden image**. During recording,
   `create-driver-test.py` invokes
   `capture.py <src>/tests/goodix55a2/capture.png`, so the reference PNG is
   written straight into the test dir. During replay the runner writes to a
   temp dir and, if `capture.png` exists in the test dir, compares every
   greyscale byte via cairo (`cmp_pngs`, `umockdev-test.py:36-57,105-107`).

4. **`custom.py` + `custom.pcapng`** — for non-image drivers or richer flows
   (enroll/verify/identify/delete). `custom.py` is **not a protocol/device
   mock**; it is an ordinary libfprint API test script (see
   `tests/goodixmoc/custom.py`). If `custom.py` already exists in the target
   dir at record time, `create-driver-test.py` runs **that instead of
   `capture.py`** and names the filtered capture **`custom.pcapng`**
   (`create-driver-test.py:127-131`). At replay, `custom()` runs
   `umockdev-run … -p …=custom.pcapng -- python3 <dir>/custom.py`
   (`umockdev-test.py:109-111`).

5. **`capture.ioctl`** (legacy, e.g. `tests/elan/`) — old umockdev usbfs-ioctl
   recording format. The runner uses `-i <dev>=capture.ioctl` when no
   `capture.pcapng` exists. New tests should use pcapng.

The runner executes whichever of `capture.*` / `custom.*` globs exist
(`umockdev-test.py:113-118`). On failure it copies the temp output PNGs to
`errors/<test-dir-name>/` relative to meson’s test working directory
(`umockdev-test.py:120-124`; locate with
`find build -path '*errors/goodix55a2*'`).

### 1.3 What meson does (1.94.5 format)

`tests/meson.build:24-43` is a plain list:

```meson
drivers_tests = [
    'aes2501', ..., 'goodixmoc', 'nb1010', ...
]
```

For each entry (`tests/meson.build:103-127`), `driver_name` is the part before
the first `-`; if that driver is in `supported_drivers` and libgusb ≥ 0.3.0, it
registers:

```meson
test(driver_test, python3,
     args: [umockdev_test.full_path(),
            meson.current_source_dir() / driver_test],
     env: driver_envs,          # FP_DRIVERS_WHITELIST=<driver>, FP_DEVICE_EMULATION=1, ...
     suite: ['drivers'],
     timeout: 15,
     depends: libfprint_typelib)
```

Otherwise it registers `sh -c 'exit 77'` (skip). If `umockdev-run` is missing,
`umockdev-test.py` itself prints a message and `exit(77)`
(`umockdev-test.py:24-27`), so the test shows **SKIP**, not FAIL. pcap replay
additionally requires umockdev ≥ 0.16.3 (or `CI_PROJECT_NAME=libfprint`);
Fedora’s 0.20.0 is fine.

The newer 1.94.100 tree changed this to a dict
(`tests/meson.build:34-67`) with per-test `timeout`, `should_fail`,
`test_types` (`['custom','capture']` default; it probes for
`<type>.py/.png/.ioctl/.pcapng`), and passes `--test <type>` to a newer
`umockdev-test.py` (argparse; supports `--test capture|custom`). The target
1.94.5 tree has **no `test_types` concept** — artifact presence is the only
selector.

---

## 2. Exact recording runbook for THIS machine (Fedora 45)

### 2.1 Read-only facts gathered

```
lsusb:                 Bus 003 Device 008: ID 27c6:55a2 Goodix FingerPrint Device
udev sysfs path:       /devices/pci0000:00/0000:00:14.0/usb3/3-7
                       (replay syspath = /sys/devices/pci0000:00/0000:00:14.0/usb3/3-7)
BUSNUM/DEVNUM:         003 / 008
lockdown:              [none] integrity confidentiality   (none active; payloads captured)
Secure Boot:           disabled (mokutil)
usbmon:                usbmon built into kernel; /dev/usbmon0..4 exist (root 0600)
fprintd:               inactive, no fprintd process at check time
umockdev:              NOT installed (no umockdev-record/run; rpm absent; no python umockdev module)
tshark/dumpcap:        NOT installed (wireshark-cli absent)
python3-gobject:       3.58.1 installed (gi works; FPrint 2.0 typelib importable)
python3-cairo:         1.28.0 installed
dnf available:         umockdev-0.20.0-1.fc45 (x86_64), wireshark-cli-4.6.11-1.fc45
existing build:        /tmp/opencode/community-pr/build configured:
                         introspection=true, drivers=goodix55a2 (only that driver),
                         build/tests/create-driver-test.py generated,
                         build/tests/test-goodix55a2 present and passing
```

Note: the source tree and existing `build/` are root-owned in this environment,
and the recorder requires root anyway.

### 2.2 Packages (do NOT install while documenting; run when building the milestone)

```sh
sudo dnf install -y umockdev wireshark-cli python3-gobject python3-cairo
```

- `umockdev` provides `/usr/bin/umockdev-record`, `/usr/bin/umockdev-run`,
  `libumockdev`, and `UMockdev-1.0.typelib` (the GIR bindings). **There is no
  `python3-umockdev` package in Fedora and none is needed**: the test scripts
  only shell out to the binaries and use `gi` for FPrint/cairo.
- `wireshark-cli` provides **both `tshark` and `dumpcap`** (verified via
  `dnf repoquery --whatprovides /usr/bin/tshark|/usr/bin/dumpcap`). The
  recorder calls `tshark` directly; dumpcap is just its capture backend.
- `python3-gobject` + `python3-cairo` are already present; listing them makes
  the runbook self-contained.
- usbmon is built-in here. On a kernel without it: `sudo modprobe usbmon`.

### 2.3 Pre-flight

```sh
# Stop the daemon so it cannot hold/claim the interface or react to the USB reset:
sudo systemctl stop fprintd
# (fprintd is D-Bus activated; just avoid running fprintd-enroll/verify/list
#  clients during recording. No need to mask it.)

# Confirm capture will retain bulk-IN payloads:
cat /sys/kernel/security/lockdown        # must show [none], NOT [confidentiality]
ls -l /dev/usbmon3                       # bus 3 -> usbmon3
lsusb | grep 27c6:55a2                   # expect Bus 003 Device 008
```

**Lockdown warning (real trap, from the 533c project):** if the bracket is on
`confidentiality` (typically Secure Boot), usbmon reports correct transfer
lengths but zeroes every bulk-IN payload even for root, producing a pcap with
all requests and no replies. This machine is `[none]` + Secure Boot disabled,
so it is not affected. On a locked-down host, record from a VM guest without
lockdown (their `vm/usbmon-capture-in-vm.sh` approach).

### 2.4 Build the tree (already done here; included for completeness)

```sh
cd /tmp/opencode/community-pr
# Fresh configure would be:
#   meson setup build -Dintrospection=enabled -Ddrivers=goodix55a2
ninja -C build
meson test -C build goodix55a2 --print-errorlogs   # sanity: unit test OK (11 pass, 1 skip)
```

The generated recorder is `build/tests/create-driver-test.py` with
`SRCDIR='/tmp/opencode/community-pr'`, `BUILDDIR='…/build'` baked in. It
re-execs itself with `LD_LIBRARY_PATH=…/build/libfprint`,
`GI_TYPELIB_PATH=…/build/libfprint`, `FP_DEVICE_EMULATION=1`, so it uses the
built driver/typelib, not the system install.

### 2.5 Record the swipe capture

```sh
cd /tmp/opencode/community-pr/build
sudo tests/create-driver-test.py goodix55a2
```

What the script does (`create-driver-test.py.in`):

1. Requires euid 0 and `tshark` on `PATH`; enumerates exactly one supported
   reader through the built FPrint typelib; reads bus/device numbers from GUsb
   (here `3`/`8`).
2. `mkdir -p <src>/tests/goodix55a2` and writes `device` via
   `umockdev-record /dev/bus/usb/003/008`.
3. Opens/resets/closes the USB device via GUsb (“descriptors could be missing
   in the dump otherwise”).
4. Forks `tshark -q -i usbmon3 -w /tmp/capture-unfiltered.pcapng`.
5. Sleeps 1 s, then prints
   `### Capturing fingerprint, please swipe or press your finger on the reader`
   and runs:
   `python3 <src>/tests/capture.py <src>/tests/goodix55a2/capture.png`.
6. Stops tshark and filters
   `usb.bus_id == 3 and usb.device_address == 8` into
   `<src>/tests/goodix55a2/capture.pcapng`.

**How many swipes:** exactly **one gesture**. `capture.py` performs one
`open_sync()` (the driver itself streams 13 calibration frames during open —
no finger needed for those) and then one `capture_sync(True)`. For 55a2 the
scan state machine keeps a stripe only while the finger is present and the
frame differs from the last kept stripe by MAD > 22, ends the gesture after
several finger-absent frames, and submits only if it collected
**≥ `GOODIX55A2_SWIPE_MIN_STRIPES` = 12 distinct stripes** (hard cap 60
stripes / 250 raw frames). Each stripe is a 176×54 frame cropped to 168×48.
So use **one smooth, full-length swipe at normal speed**; a short swipe yields
`FP_DEVICE_RETRY_TOO_SHORT`, `capture.py` exits non-zero, and the recorder
aborts before writing the filtered pcap — just run the recorder again.

**Privacy:** `capture.png` is a plaintext fingerprint image, and the image
packets in `capture.pcapng` are only TLS-encrypted under the **public all-zero
PSK** (the randoms and PSK are known, so the pcap is decryptable by anyone).
Per `tests/README.md`, use the **side of the finger, arm, or another
non-identifying body surface** for the committed fixture.

**Files written:**

- `/tmp/opencode/community-pr/tests/goodix55a2/device`
- `/tmp/opencode/community-pr/tests/goodix55a2/capture.png` (golden)
- `/tmp/opencode/community-pr/tests/goodix55a2/capture.pcapng`
- `/tmp/capture-unfiltered.pcapng` (temporary full-bus capture, overwritten)

The files are root-owned; restore ownership before committing:

```sh
sudo chown -R sugeethjsa:sugeethjsa /tmp/opencode/community-pr/tests/goodix55a2
```

### 2.6 Meson hunk to register the replay test (1.94.5 format)

Edit `tests/meson.build`, `drivers_tests` list (after `'goodixmoc',`, line 39):

```diff
     'vfs7552',
     'goodixmoc',
+    'goodix55a2',
     'nb1010',
     'egis0570',
     'fpcmoc',
 ]
```

That is the **only** meson change required in this tree: the runner auto-detects
`capture.pcapng`/`capture.png` (and any `custom.*`). No `test_types` field
exists in this format. The driver is already in `default_drivers`
(`meson.build:127`) and in the current build’s `drivers=goodix55a2`, so the
`driver_name in supported_drivers` condition is true.

**Name-collision caveat (verified empirically with a throwaway project):** the
pure unit test is also named `goodix55a2`. Meson allows duplicate test names as
long as suites differ (`unit-tests` vs `drivers`). Consequences:

```sh
meson test -C build goodix55a2                         # runs BOTH unit + replay
meson test -C build --suite unit-tests goodix55a2      # only the C unit test
meson test -C build --suite drivers    goodix55a2      # only the umockdev replay
```

The driver test inherits the fixed `timeout: 15` from the loop; the simple list
format has no per-test timeout knob (the newer dict format does).

For the newer 1.94.100 dict format (if forward-porting), the equivalent entry
is:

```python
'goodix55a2': { 'timeout': 30, 'test_types': ['capture'] },
```

### 2.7 Manual replay / debugging without meson

```sh
# After installing umockdev (syspath comes from the device file's P: line):
umockdev-run \
  -d /tmp/opencode/community-pr/tests/goodix55a2/device \
  -p /sys/devices/pci0000:00/0000:00:14.0/usb3/3-7=/tmp/opencode/community-pr/tests/goodix55a2/capture.pcapng \
  -- python3 /tmp/opencode/community-pr/tests/capture.py /tmp/replay.png

# Inspect the recording (after installing wireshark-cli):
tshark -r tests/goodix55a2/capture.pcapng -Y 'usb.endpoint_address == 0x82' | head
UMOCKDEV_DEBUG=all umockdev-run ...   # verbose replayer diagnostics
```

**Expected today:** replay enumerates and runs the plaintext open commands
(`0xa8` firmware, `0xa2` reset, `0xa6` OTP, `0xe4` PMK hash), feeds the recorded
TLS ClientHello (`0xd0`), and fails in `OPEN_TLS_CONNECT_PROCESS` /
`OPEN_TLS_FINISH_PROCESS` with `GF3206 TLS handshake failed` / OpenSSL decrypt
errors, so `capture.py` exits non-zero and no PNG is produced.

---

## 3. CI replay mechanics, determinism, and the TLS blocker

### 3.1 What the replay actually proves

In CI, `meson test` runs `umockdev-test.py <src>/tests/goodix55a2` with
`FP_DRIVERS_WHITELIST=goodix55a2`, `FP_DEVICE_EMULATION=1`,
`LD_LIBRARY_PATH`/`GI_TYPELIB_PATH` pointed at the build. `umockdev-run`
preloads `libumockdev-preload`, redirects `/sys`, `/dev/bus/usb` and usbfs
ioctls into a sandbox built from `device`, and streams the pcapng URBs in
order. No root and no hardware are needed for replay.

For a plaintext image driver (e.g. `aes2501`), this deterministically replays
the whole open + swipe + assembly path, and the golden-PNG comparison proves
pixel-identical image output. **A `capture` test does NOT exercise
enrollment, verification, or NBIS matching** — `capture.py` only calls
`capture_sync`. Matching would require a `custom.py` that runs
`enroll_sync`/`verify_sync`/`identify` (like `goodixmoc/custom.py`), recorded
with a pcap covering multiple swipes.

### 3.2 Determinism

- **USB/framing layer: deterministic.** pcap replay is strictly in-order; the
  driver’s command bytes are fixed (no sequence numbers, no host nonces outside
  TLS; `g_get_monotonic_time()` is used only for timeouts). Timing delays
  (e.g. the 10 ms `OPEN_TLS_SETTLE`) elapse for real but do not change bytes.
- **Image pipeline: deterministic.** Same replayed frames → same crop,
  calibration, assembly and normalization → byte-identical PNG (the harness
  compares the green channel byte-for-byte).
- **TLS layer: NOT replayable from a recorded pcap with the current driver.**

### 3.3 Why the TLS-PSK handshake cannot replay (cryptographic reason)

`goodix55a2.c` runs an **OpenSSL TLS 1.2 server**
(`TLS_server_method()`, cipher `PSK-AES128-CBC-SHA256`, PSK callback returning
the static zero PSK). The sensor is the TLS client. In TLS 1.2 PSK key
exchange, the master secret and key block are derived as

```
master_secret = PRF(pre_master_secret, "master secret",
                    ClientHello.random + ServerHello.random)
```

- `ClientHello.random` comes from the sensor’s recorded ClientHello → **fixed**
  by the pcap.
- `ServerHello.random` is generated by the host’s OpenSSL on every run →
  **fresh random**. The driver installs no custom RAND method and sets no fixed
  random (`grep RAND_/SSL_set_…` shows only BIO/accept setup).
- Therefore the replayed client `Finished` and all encrypted image records
  (encrypted/MACed under the **recorded** session keys) cannot be decrypted or
  verified under the **new** session keys. `SSL_do_handshake()` returns a
  decryption/bad-record-MAC error and open fails. The in-order replayer cannot
  re-encrypt anything; it only plays bytes.

`FP_DEVICE_EMULATION=1` does not help: in this tree the only driver-core use is
`fpi-print.c:295` forcing `rand_id = 0` for print IDs; `goodix55a2` has **zero**
`FP_DEVICE_EMULATION` references and no other randomness hook (its only
`g_getenv` uses are `GOODIX55A2_PSK_FILE` and `GOODIX55A2_DUMP_DIR`).

### 3.4 Precedent: no TLS Goodix driver has a passing pcap test

- `tests/goodixmoc/` is the only Goodix umockdev test in this tree. The
  `goodixmoc` driver (`libfprint/drivers/goodixmoc/goodix.c`,
  `goodix_proto.c`) contains **no TLS/SSL/crypto handshake**; its
  `custom.py` full enroll/list/verify/identify/delete flow replays
  deterministically from one `custom.pcapng`. It is not evidence that a TLS
  Goodix flow replays.
- There is **no `goodixtls`/`goodix511` TLS driver in either libfprint tree**,
  and `goodix55a2` is the only driver in these trees using OpenSSL TLS
  (`grep -r SSL_CTX_new libfprint/drivers`). Upstream `drivers_tests` has no
  TLS-PSK Goodix entry.
- The sibling reverse-engineering workspace contains a native TLS Goodix
  driver effort for `27c6:533c` (`findings/clones/goodix-533c-re/`, with a
  `vendor/libfprint-goodixtls` submodule and `tests/goodix533c/capture.pcapng`).
  Its `NOTES.md` (sections “umockdev test harness added…” and “PR opened,
  umockdev fixture gap resolved (mostly)”) documents, after fixing (1)
  lockdown-zeroed IN payloads and (2) a pcap/`device` bus-number mismatch,
  that replay then worked **“through the entire non-TLS open() sequence”**,
  but:

  > “replay still can’t get past the TLS handshake itself … the replayed
  > ClientHello gets fed into the driver’s own embedded TLS server, whose
  > `SSL_accept()` generates a genuinely fresh ServerHello (new randomness …)
  > every run — output that can never byte-match a previously recorded
  > session. No pcap fix can address this; `custom.py` stays scoped to
  > discovery/feature-flags.”

  Their green umockdev test asserts only discovery/feature flags; their
  follow-up is a test-only entry point that stops before TLS. This matches the
  analysis above exactly.
- The `goodix55b4-milan` sibling tree took the no-USB route for TLS:
  `findings/clones/libfprint-goodix55b4-milan/tests/test-goodixtls.c` is an
  **in-process loopback test** — an OpenSSL client configured like the sensor
  plays against the driver’s memory-BIO TLS server. That is the proven pattern
  for testing this TLS layer without hardware or pcap.

### 3.5 Options for the milestone

**Option A — full swipe `capture` replay (blocked, record for the future).**
You can still record `device`/`capture.pcapng`/`capture.png` now (one swipe),
but do **not** add `goodix55a2` to `drivers_tests` expecting green. If the entry
is added anyway, the meson test fails at TLS. The newer meson format could mark
it `'should_fail': true`, but the 1.94.5 list format has no such knob and an
expected-fail TLS test is not upstreamable.

Future fixes that would make A viable (all are driver/test-infrastructure
work, not recording work):

1. A test/emulation hook that makes the TLS server reproduce the **exact
   recorded ServerHello random** (custom OpenSSL RAND source fed from bytes
   extracted out of the pcap) — brittle across OpenSSL versions.
2. A key-aware umockdev transformation/proxy that decrypts the recorded
   session and re-encrypts to the live host keys — substantial new tooling.
3. A **test-only driver entry point** that runs the plaintext open sequence up
   to `OPEN_TLS_PREPARE` and stops (the 533c plan), giving replay coverage of
   framing/OTP/PMK without the cryptographic stage.

**Option B — green discovery/feature `custom` test now (recommended umockdev
milestone).** The harness still requires `device` + a `custom.pcapng`, but
`custom.py` never opens the device, so TLS is never reached. Layout:

```
tests/goodix55a2/device
tests/goodix55a2/custom.pcapng     # copy of a recorded session (see below)
tests/goodix55a2/custom.py
```

Do **not** leave `capture.*` files in that directory, or the runner will also
execute the (TLS-blocked) capture path. Minimal `custom.py`:

```python
#!/usr/bin/python3
import sys, traceback, gi
gi.require_version('FPrint', '2.0')
from gi.repository import FPrint
sys.excepthook = lambda *a: (traceback.print_exception(*a), sys.exit(1))

c = FPrint.Context()
c.enumerate()
devices = c.get_devices()
assert len(devices) == 1, devices
d = devices[0]
assert d.get_driver() == "goodix55a2"
assert d.has_feature(FPrint.DeviceFeature.CAPTURE)
assert d.has_feature(FPrint.DeviceFeature.IDENTIFY)
assert d.has_feature(FPrint.DeviceFeature.VERIFY)
assert not d.has_feature(FPrint.DeviceFeature.STORAGE)
assert not d.has_feature(FPrint.DeviceFeature.STORAGE_LIST)
print("goodix55a2 discovery/features OK")
```

Recording recipe that yields a valid `custom.pcapng`: run the normal recorder
once (Option A) to get a complete `capture.pcapng`, then in the test dir:

```sh
cp capture.pcapng custom.pcapng
# add custom.py, then remove the capture artifacts so only custom.* runs:
rm capture.pcapng capture.png
```

(Alternatively pre-place `custom.py` and run the recorder; it then runs the
discovery script itself and writes `custom.pcapng` directly — but that capture
may contain zero URBs, so the copy-from-a-full-session route is safer.) Then
add the same `'goodix55a2'` meson entry from §2.6. In CI this verifies
descriptor parsing, udev matching, driver binding and feature flags with no
hardware.

**Option C — pure unit tests (best no-hardware milestone).** See §4. These are
fully deterministic, already wired, and are what can be completed and merged
without any capture.

---

## 4. Extending the pure unit test `tests/test-goodix55a2.c`

### 4.1 How it is wired

- `tests/meson.build:151-156` lists `goodix55a2` in `unit_tests`.
- `tests/meson.build:196-213` builds `test-goodix55a2` from
  `test-goodix55a2.c` **plus two driver translation units**:
  ```meson
  if test_name == 'goodix55a2'
      test_extra_sources += '../libfprint/drivers/goodix55a2-image.c'
      test_extra_sources += '../libfprint/drivers/goodix55a2-secrets.c'
  endif
  ```
  All protocol/image helpers declared in `goodix55a2.h` live in
  `goodix55a2-image.c`, and the PSK/consent helpers declared in
  `goodix55a2-secrets.h` live in `goodix55a2-secrets.c` — so every public
  helper is reachable. The SSM/device code and the static PSK-write constants
  (`psk_id_payload`, `zero_psk_wb_hex`, …) stay in `goodix55a2.c` and are **not
  linkable** from the unit test.
- The test links `libfprint_private_dep` and `test_utils`; meson sets
  `G_DEBUG=fatal-warnings`, so **any unexpected g_warning/g_critical aborts
  the test** — avoid calls like `goodix55a2_assemble_swipe(NULL)` unless wrapped
  in `g_test_expect_message()`.
- New cases need **no meson change**: write a `static void test_xxx(void)`,
  register it in `main()` with
  `g_test_add_func("/goodix55a2/<group>/<name>", test_xxx);`, then rebuild.
- To add a **separate new binary**, append its name to `unit_tests` and extend
  the `test_extra_sources` conditional (or, in the 1.94.100 tree, the
  `test_sources` list at lines ~354-360 and `unit_tests_deps`).

### 4.2 Build/run commands

```sh
ninja -C /tmp/opencode/community-pr/build

# via meson (sets all env; name collides with the future driver test):
meson test -C /tmp/opencode/community-pr/build --suite unit-tests goodix55a2 \
           --print-errorlogs

# direct binary (meson build rpath makes LD_LIBRARY_PATH unnecessary):
/tmp/opencode/community-pr/build/tests/test-goodix55a2 --tap
/tmp/opencode/community-pr/build/tests/test-goodix55a2 -p /goodix55a2/psk
/tmp/opencode/community-pr/build/tests/test-goodix55a2 \
    -p /goodix55a2/protocol/command-builder
```

Current baseline (verified): 12 registered tests; 11 OK,
`/goodix55a2/image/real-fixture` SKIPs unless `GOODIX55A2_FIXTURE_DIR` points
at `frame_390.*` fixtures.

### 4.3 Concrete cases that can be added NOW (no hardware)

Exact byte vectors below were generated from the Python bridge formulas in
`/tmp/opencode/55a2-linux/bridge/goodix55a2-bridge.py` (`pack`/`proto`); the
`0xa8` vector reproduces the test’s existing expected bytes exactly, and the
Python `PMK_HASH` equals the C `goodix55a2_zero_psk_hash()` (verified
byte-for-byte).

1. **Pin the zero-PSK hash to the Python tool.** The current PSK test builds
   its reply from `goodix55a2_zero_psk_hash()` itself, so it never pins the
   known constant. Assert equality with the literal (== bridge `PMK_HASH`):
   ```c
   static const guint8 expected_zero_hash[32] = {
     0x81,0xb8,0xff,0x49,0x06,0x12,0x02,0x2a,
     0x12,0x1a,0x94,0x49,0xee,0x3a,0xad,0x27,
     0x92,0xf3,0x2b,0x9f,0x31,0x41,0x18,0x2c,
     0xd0,0x10,0x19,0x94,0x5e,0xe5,0x03,0x61 };
   g_assert_cmpmem(goodix55a2_zero_psk_hash(), 32, expected_zero_hash, 32);
   ```

2. **Python-derived command framing vectors.** For each
   `(cmd,payload,prefix)` assert `goodix55a2_build_command()` output starts
   with these bytes (all packets are zero-padded to 64):
   - reset `0xa2`, payload `05 14`:
     `a0 06 00 a6 a2 03 00 05 14 ec`
   - PMK query `0xe4`, payload `07 00 02 bb 00 00 00 00`:
     `a0 0c 00 ac e4 09 00 07 00 02 bb 00 00 00 00 f9`
   - capture `0x20`, payload `01 00`:
     `a0 06 00 a6 20 03 00 01 00 86`
   - TLS connect `0xd0`, payload `00 00`:
     `a0 06 00 a6 d0 03 00 00 00 d7`
   These are the C equivalent of the bridge’s
   `pack(proto(cmd, payload))` and guard both checksum bytes
   (`sum8(hdr)` and `0xaa - sum(body)`).

3. **`goodix55a2_build_tls` container + `parse_tls_reply` round-trip.**
   For payload `16 03 03 00 05 01 02 03 04 05`, the logical container is
   `b0 0a 00 ba 16 03 03 00 05 01 02 03 04 05` (header type `0xb0`, LE length
   10, checksum `0xba`). Assert header fields, payload copy, and zero padding
   to 64. Then call `goodix55a2_parse_tls_reply(pkt, /*logical len*/14, …)`
   and assert the payload. Note the parser uses **strict**
   `length == payload_len + 4` validation, so pass the logical length, not
   `packet->len` (64) — the padding is a USB-transport detail.

4. **`goodix55a2_validate_container` matrix.** Accept the known ACK container
   `a0 06 00 a6 …` at length 10; reject with `FP_DEVICE_ERROR_PROTO`:
   length < 4; wrong type byte (`data[0]=0xb2` for an `0xa0` expectation);
   bad header checksum (`data[3] ^= 0xff`); length one too short/long.

5. **TLV layout decode (query + PMK reply).** Decode with `memcpy` (avoid
   unaligned casts): query payload `07 00 02 bb 00 00 00 00` → tag
   `0xbb020007`, length `0`; reply prefix
   `00 07 00 02 bb 20 00 00 00` → status `0x00`, same tag, length `0x20`
   (32). This documents the TLV `0xbb020007` contract independently of
   `goodix55a2_check_pmk_hash()`.

6. **`goodix55a2_finger_metrics` synthetic frames.** Interior pixel count is
   `(176-2)*(54-2) = 174*52 = 9048`. All-zero → `mean==0`,
   `active_fraction==0`; constant 100 → `mean==100`, fraction `1.0`
   (threshold is strict `> 24`); constant 24 → fraction `0.0`; a frame where
   exactly half the interior pixels are 25 → fraction ≈ 0.5.

7. **`goodix55a2_crop_stripe` corner mapping.** Set sentinels at source
   `(y=3,x=4)`, `(y=50,x=171)`, `(y=20,x=100)` and assert they land at
   stripe indices `0`, `47*168+167`, `17*168+96` respectively; assert border
   source rows/cols (0-2, 51-53, 0-3, 172-175) are ignored.

8. **`goodix55a2_assemble_swipe` geometry.** One synthetic frame → image
   168×48; 60 frames → 168×2880; assert `delta_y` is
   `0, 48, 96, …` and `delta_x == 0` (the existing 13-frame test covers the
   middle; add the 1-frame and 60-frame boundaries). Do not pass NULL under
   `G_DEBUG=fatal-warnings` unless expecting the g_return message.

9. **`goodix55a2_normalize` constant-frame behavior.** A corrected frame that
   is uniformly 100 makes `low == high`, so the output is all zero (the
   existing gradient test covers the stretch path); add an all-zero frame
   (already partially covered) and assert output dimensions/stride handling.

10. **PSK file parser edge cases** (`goodix55a2_psk_load_file`): uppercase hex
    accepted; spaces/CRLF skipped; a 63-char or 65-char key line rejected;
    non-hex rejected; only one line rejected; a third line ignored
    (`g_strsplit(..., "\n", 3)`); a directory path returns an error. The
    missing-default-path zero-PSK fallback is already covered.

11. **`goodix55a2_unpack_frame` length guard.** Any `packed_len !=
    GOODIX55A2_PACKED_FRAME_SIZE` (`176*84 = 14784`) returns FALSE with
    `FP_DEVICE_ERROR_PROTO` (the happy path is already tested).

12. **Consent-token macros + safe read-only check.** Assert
    `GOODIX55A2_PSK_RESET_REQUEST_MAGIC` equals
    `"GOODIX55A2_RESET_ZERO_PSK_REQUEST_V1"` and that
    `GOODIX55A2_PSK_RESET_REQUEST_PATH` ends with
    `"/goodix55a2/reset-zero-psk.request"` under
    `"/var/lib/fprint"`. `goodix55a2_reset_request_present()` may be called
    read-only (it is FALSE now — `/var/lib/fprint/goodix55a2/` does not
    exist). **Do not call `goodix55a2_reset_request_consume()` in a test
    against the real fixed path** — it unlinks a real administrator-armed
    token. A hermetic lifecycle test (valid magic → present; wrong magic /
    >4096 bytes → absent; consume unlinks) is possible by adding a test-target
    c_arg `-DGOODIX55A2_FPRINT_STATE_DIR="/tmp/…"` (the header already
    `#ifndef`s the state dir) so the path macro redirects into a temp dir;
    that requires a small meson `c_args` addition for the test executable.

A future, larger no-hardware TLS test can follow
`findings/clones/libfprint-goodix55b4-milan/tests/test-goodixtls.c`: drive the
driver’s memory-BIO TLS functions from an in-process OpenSSL client. For 55a2
the `tls_*` functions are `static` in `goodix55a2.c`, so this needs a small
refactor (extract a `goodix55a2-tls.c` module) or compiling `goodix55a2.c`
into the test target.

---

## 5. Quick reference

```sh
# status
rpm -q umockdev wireshark-cli || true
which umockdev-run umockdev-record tshark
cat /sys/kernel/security/lockdown
systemctl is-active fprintd; lsusb | grep 27c6:55a2

# install (when building the milestone)
sudo dnf install -y umockdev wireshark-cli python3-gobject python3-cairo

# record (one swipe; fprintd stopped)
sudo systemctl stop fprintd
cd /tmp/opencode/community-pr/build && sudo tests/create-driver-test.py goodix55a2

# run tests
meson test -C /tmp/opencode/community-pr/build --suite unit-tests goodix55a2
meson test -C /tmp/opencode/community-pr/build --suite drivers    goodix55a2   # after hunk + umockdev install
meson test -C /tmp/opencode/community-pr/build goodix55a2 --print-errorlogs

# manual replay
umockdev-run -d tests/goodix55a2/device \
  -p /sys/devices/pci0000:00/0000:00:14.0/usb3/3-7=tests/goodix55a2/capture.pcapng \
  -- python3 tests/capture.py /tmp/replay.png
```

Key source references: `tests/README.md`, `tests/meson.build`,
`tests/umockdev-test.py`, `tests/create-driver-test.py.in`, `tests/capture.py`,
`tests/goodixmoc/custom.py`, `tests/aes2501/`,
`libfprint/drivers/goodix55a2.c` (TLS ~518-650, open states ~880-1260,
swipe completion ~1660-1830), `libfprint/drivers/goodix55a2-image.c`
(framing/TLV/image helpers), `libfprint/drivers/goodix55a2-secrets.c`
(PSK hash + consent token), `/tmp/opencode/55a2-linux/bridge/goodix55a2-bridge.py`
(Python protocol constants), and
`findings/clones/goodix-533c-re/NOTES.md` (independent TLS-replay wall +
lockdown/bus-number capture traps).
