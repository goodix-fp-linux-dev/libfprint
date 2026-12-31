# Goodix 55a2 (27c6:55a2) hardware capture

This directory holds the umockdev **`device`** descriptor recorded from a
physical GF3206 (`GF3206_RTSEC_APP_10062`, USB bus 3 dev 8, syspath
`…/usb3/3-7`) on 2026-12-31, plus the recorder's privacy rules.

## What is committed

- `device` — `umockdev-record` sysfs/udev/USB descriptor. It contains no unique
  serial (`ID_SERIAL` is the generic `Generic_Goodix_FingerPrint_Device`).

## What is deliberately NOT committed

`create-driver-test.py goodix55a2` also writes:

- `capture.pcapng` — the full USB session (3574 frames), including the
  TLS-encrypted swipe image;
- `capture.png` — the assembled swipe, **168×672 (14 stripes)**.

The sensor uses the well-known all-zero PSK, so the encrypted image records are
**decryptable by anyone with the public key**. Together with the PNG these are
recoverable biometric data, so `.gitignore` excludes them. A private copy of
this session is kept out of tree on the recording machine
(`~/goodix55a2-corpus/`).

## Pre-TLS replay test (`custom.py` + `custom.pcapng`)

A full-session pcap cannot be replayed through the driver's TLS-PSK handshake:
the host generates a fresh ServerHello random per run, so the recorded client
`Finished` and encrypted image records fail MAC/decrypt on replay. This is the
same limitation documented by the `goodix533c` fixture (PR #40).

Instead, `custom.pcapng` is the recorded session **truncated just before the
`0xd0` TLS-connect command** (frames 1–32): the deterministic, finger-free
setup sequence. `custom.py` is a small raw-pyusb commander that replays the
NOP preamble and the four RPCs — firmware `0xa8`, preset-PSK hash `0xe4`,
reset `0xa2`, OTP `0xa6` — checking outer/inner checksums, ACK command echo,
the `GF3206` firmware string, and the zero-PSK hash. It deliberately does not
open the full libfprint device (whose SSM would proceed into TLS).

It is registered as the `drivers:goodix55a2` meson/umockdev test and passes
under `umockdev-run`. The IN transfer size in `custom.py` must stay `32768`
to match the recorded URB metadata. If `pyusb` is missing the script exits
`77`, which `umockdev-test.py` propagates as a meson skip.

The pure framing/image/PSK behavior is additionally covered by
`tests/test-goodix55a2.c` (24 cases, including cross-implementation
equivalence with the community `goodix_proto.c`).

### Re-run manually

```sh
meson test -C build --suite drivers goodix55a2 --print-errorlogs
# or directly:
umockdev-run -d tests/goodix55a2/device \
  -p /sys/devices/pci0000:00/0000:00:14.0/usb3/3-7=tests/goodix55a2/custom.pcapng \
  -- python3 tests/goodix55a2/custom.py
```

## Re-record locally

```sh
sudo systemctl stop fprintd
sudo dnf install -y umockdev wireshark-cli   # if missing
cd build
sudo ./tests/create-driver-test.py goodix55a2
# one slow, full-length swipe (>= 12 distinct stripes); a short tap aborts
sudo chown -R "$USER":"$USER" ../tests/goodix55a2
```
