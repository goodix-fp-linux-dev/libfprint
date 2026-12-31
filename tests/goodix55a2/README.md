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

## Why there is no replayable `capture.pcapng` test yet

A full-session pcap cannot be replayed through the driver's TLS-PSK handshake:
the host generates a fresh ServerHello random per run, so the recorded client
`Finished` and encrypted image records fail MAC/decrypt on replay. This is the
same limitation documented by the `goodix533c` fixture (PR #40).

The committable replay target is a **finger-absent, pre-TLS `custom.pcapng`**
covering the deterministic command sequence (firmware `0xa8`, preset-PSK hash
`0xe4`, reset `0xa2`, OTP `0xa6`) driven by a small `custom.py` that stops
before TLS — or a deterministic-RNG/test-key hook. The pure framing/image/PSK
behavior is already covered by `tests/test-goodix55a2.c` (24 cases, including
cross-implementation equivalence with the community `goodix_proto.c`).

## Re-record locally

```sh
sudo systemctl stop fprintd
sudo dnf install -y umockdev wireshark-cli   # if missing
cd build
sudo ./tests/create-driver-test.py goodix55a2
# one slow, full-length swipe (>= 12 distinct stripes); a short tap aborts
sudo chown -R "$USER":"$USER" ../tests/goodix55a2
```
