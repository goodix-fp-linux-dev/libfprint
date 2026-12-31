# Goodix GF3206 (27c6:55a2) PSK provisioning tools

The libfprint `goodix55a2` driver talks to the sensor over a TLS-PSK
session. It **never writes the sensor PSK**: on open it reads the
provisioned PSK's PMK hash (preset-PSK read `0xe4`, TLV `0xbb020007`)
and compares it against the selected key. On mismatch it refuses to
open with `FP_DEVICE_ERROR_NOT_SUPPORTED`. Choosing the PSK is a
one-time, explicit decision made with one of these tools. Stop
fprintd before running either tool.

## Option A: provision the zero PSK (Linux-only)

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
