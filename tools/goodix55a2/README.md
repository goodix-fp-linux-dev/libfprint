# Goodix GF3206 (27c6:55a2) PSK provisioning tools

The libfprint `goodix55a2` driver talks to the sensor over a TLS-PSK
session. It **never writes the sensor PSK on its own**: on open it reads
the provisioned PSK's PMK hash (preset-PSK read `0xe4`, TLV
`0xbb020007`) and compares it against the selected key. On mismatch it
refuses to open with `FP_DEVICE_ERROR_NOT_SUPPORTED`. The only way the
driver itself writes a PSK is the explicit, one-shot consent-token flow
below (`request-reset`). Otherwise choosing the PSK is a one-time,
explicit decision made with one of the standalone tools.

## Recommended: the compiled `goodix55a2-psk-tool`

A small C/libusb utility is built and installed by meson whenever
`libusb-1.0` is available; users do **not** need Python or pyusb. Its
source lives in the driver tree at
[`../../libfprint/drivers/goodix55a2-psk-tool.c`](../../libfprint/drivers/goodix55a2-psk-tool.c)
and shares its consent-token definition with the driver
(`goodix55a2-psk-provision.h`).

```
goodix55a2-psk-tool status                 # print + classify the PSK hash
goodix55a2-psk-tool check --zero           # exit 0 SAME / 1 DIFFERENT
goodix55a2-psk-tool check --psk-file FILE  # compare against a psk.hex hash
goodix55a2-psk-tool reset-zero-psk         # direct USB write (stop fprintd)
goodix55a2-psk-tool request-reset           # arm an in-driver reset (seamless)
```

Every reset path shows the Windows-Hello warning and requires either
typing **`BREAK WINDOWS HELLO`** on a TTY or passing
`--i-understand-windows-hello-will-stop-working` for scripts. Without a
TTY or the flag, no write happens.

### Seamless in-driver repair (`request-reset`)

fprintd exclusively owns the sensor, so an external USB tool cannot run
while the daemon holds the interface. Instead:

1. `sudo goodix55a2-psk-tool request-reset` (read the warning, confirm).
   This only creates a root-only, one-shot token at
   `/var/lib/fprint/goodix55a2/reset-zero-psk.request`; it does not touch
   USB and does not require stopping fprintd.
2. Use the fingerprint once (e.g. `fprintd-verify`, sudo, or the lock
   screen). When the driver hits the PSK mismatch it validates the token,
   **deletes it before writing**, runs the same preset-PSK `0xe0`
   identity + white-box writes as the standalone tool, re-reads and
   verifies the `0xe4` hash, and continues the open — no restart needed.

The token is consumed exactly once. If a custom `psk.hex` is configured
the driver stays in custom-key mode and will not zero the sensor; remove
or rename the key file first (the arming command detects this and refuses).

### Direct out-of-band repair (`reset-zero-psk`)

If fprintd is stopped the tool can claim the sensor directly:

    sudo systemctl stop fprintd
    sudo goodix55a2-psk-tool reset-zero-psk
    sudo systemctl start fprintd

## Option A: provision the zero PSK with the Python tool (Linux-only)

    sudo systemctl stop fprintd
    sudo ./provision_zero_psk.py --check-only        # report only
    sudo ./provision_zero_psk.py --write-zero-psk    # actually write
    sudo systemctl start fprintd

> **Warning:** writing the zero PSK overwrites the sensor's existing
> PSK, so **Windows Hello will no longer pair with it**. The sensor
> then uses the well-known all-zero PSK. Re-running on an already
> zero-provisioned sensor is a no-op. Requires `python-pyusb`.

## Option B: keep the Windows PSK (dual-boot)

Instead of writing anything, recover the random PSK Windows paired the
sensor with and give it to the driver:

    sudo systemctl stop fprintd
    sudo mount -o ro /dev/nvme0n1p3 /mnt/win
    sudo ./recover_windows_psk.py --windows /mnt/win
    sudo umount /mnt/win
    sudo systemctl start fprintd

Windows stores its PSK on the sensor sealed with DPAPI. The tool reads
the sealed blob and PMK hash from the sensor (read-only), unseals the
key offline from the Windows installation's SYSTEM/SECURITY hives and
DPAPI master key, and writes `/etc/goodix55a2/psk.hex`:

    <32-byte PSK as 64 hex chars>
    <its 32-byte PMK hash as 64 hex chars>

Nothing is written to the sensor or to Windows, so it keeps working in
both systems. This is opt-in — without a key file the driver uses the
zero PSK exactly as in Option A. Set `GOODIX55A2_PSK_FILE` to use a key
file at another path; an explicitly named file that cannot be loaded
fails the open instead of falling back. Requires `python-pyusb` and
`impacket`; a BitLocker-encrypted Windows partition must be unlocked
first (e.g. with `dislocker` and the recovery key).

If Windows later re-pairs the sensor and changes its PSK, the driver
will refuse to open (hash mismatch) — just run the recovery tool again.

Note: the reference implementation of this recovery flow is the
`goodix55b4` driver in weirddev-milan; on the 55a2 it follows the same
preset-PSK TLVs (`0xbb020007` hash, `0xbb010002` sealed blob).

## Checking and optionally resetting from `check_psk.py`

`check_psk.py` is read-only by default. It also exposes the Windows-Hello-breaking reset behind an explicit consent gate:

    sudo systemctl stop fprintd
    sudo ./check_psk.py --zero --reset-zero-psk
    # read the warning, then type exactly: BREAK WINDOWS HELLO
    sudo systemctl start fprintd

In a script, pass `--i-understand-windows-hello-will-stop-working` together with `--reset-zero-psk` to skip the interactive phrase. Without a TTY and without that flag, the tool refuses to write. Prefer `recover_windows_psk.py` if you need to keep Windows Hello pairing.
