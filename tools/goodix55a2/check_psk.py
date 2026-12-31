#!/usr/bin/env python3
"""Read-only diagnostic for a Goodix GF3206 (27c6:55a2) PSK, with an
optional consent-gated reset to the well-known zero PSK.

By default this only sends the preset-PSK read command (0xe4, TLV
0xbb020007) — it does not start a TLS session and does not write
anything to the sensor.

Run with fprintd stopped:

    sudo systemctl stop fprintd
    sudo ./check_psk.py                       # report the sensor's PSK hash
    sudo ./check_psk.py --psk-file /etc/goodix55a2/psk.hex  # SAME/DIFFERENT
    sudo ./check_psk.py --zero                # compare against zero PSK

    # Optional Linux-only reset (this BREAKS Windows Hello pairing):
    sudo ./check_psk.py --zero --reset-zero-psk
    #   ...then type: BREAK WINDOWS HELLO
    # Scripted/non-interactive consent:
    sudo ./check_psk.py --zero --reset-zero-psk \
        --i-understand-windows-hello-will-stop-working

    sudo systemctl start fprintd

Exits 0 if the hashes match (SAME), 1 if they differ (DIFFERENT), and
2 if a requested reset was not confirmed. Requires python-pyusb.
"""

import argparse
import sys

try:
    from goodix55a2_device import ZERO_PSK_HASH, Device
except ImportError:
    import os
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from goodix55a2_device import ZERO_PSK_HASH, Device


CONSENT_PHRASE = "BREAK WINDOWS HELLO"
CONSENT_FLAG = "--i-understand-windows-hello-will-stop-working"

BREAK_WARNING = """
================================================================
  WARNING: this will BREAK Windows Hello fingerprint pairing
================================================================
The sensor currently holds a random PSK that Windows paired with.
Writing the well-known all-zero PSK overwrites it. Afterwards:

  * fingerprint sign-in / enrollment in the Windows dual-boot install
    will STOP working until you re-enroll there (which may rotate the
    PSK again);
  * the sensor will only accept the Linux zero-PSK key.

If Windows Hello on this machine matters, CANCEL and instead recover
the current Windows PSK read-only with:

    sudo ./recover_windows_psk.py --windows <windows-mount>

and supply the resulting psk.hex to the driver.

Type "{phrase}" exactly to overwrite the PSK now.
================================================================
""".strip()


def parse_psk_file(path):
    """Read a two-line psk.hex: PSK on line 1, PMK hash on line 2."""
    with open(path) as f:
        lines = [ln.strip() for ln in f if ln.strip()]
    if len(lines) < 2:
        sys.exit(f"{path}: expected two hex lines (PSK, PMK hash), "
                 f"got {len(lines)}")
    try:
        psk = bytes.fromhex(lines[0])
        pmk_hash = bytes.fromhex(lines[1])
    except ValueError as e:
        sys.exit(f"{path}: invalid hex: {e}")
    if len(psk) != 32:
        sys.exit(f"{path}: PSK line must be 32 bytes (64 hex chars), "
                 f"got {len(psk)}")
    if len(pmk_hash) != 32:
        sys.exit(f"{path}: PMK hash line must be 32 bytes (64 hex chars), "
                 f"got {len(pmk_hash)}")
    return pmk_hash


def confirm_break_windows_hello(assume_yes):
    """Return True only with explicit flag or exact typed agreement."""
    if assume_yes:
        print(f"\n{CONSENT_FLAG} given; proceeding without interactive prompt.")
        return True

    print(BREAK_WARNING.format(phrase=CONSENT_PHRASE))
    if not sys.stdin.isatty():
        print("\nRefusing to reset: no interactive terminal and "
              f"{CONSENT_FLAG} was not supplied.\n"
              "Re-run in a terminal, or pass the flag from a script.")
        return False

    try:
        answer = input("\nType the phrase to continue, or press Enter to "
                       "abort: ").strip()
    except (EOFError, KeyboardInterrupt):
        print()
        return False
    if answer != CONSENT_PHRASE:
        print("Confirmation did not match; aborted without changes.")
        return False
    return True


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--psk-file", metavar="PATH",
                    help="compare against the PMK hash in this psk.hex file")
    ap.add_argument("--zero", action="store_true",
                    help="compare against the all-zero PSK hash")
    ap.add_argument("--reset-zero-psk", "--write-zero-psk",
                    dest="reset_zero_psk", action="store_true",
                    help="after the check, overwrite the sensor PSK with the "
                         "all-zero PSK (this breaks Windows Hello); requires "
                         "an explicit warning confirmation")
    ap.add_argument(CONSENT_FLAG, dest="consent", action="store_true",
                    help="confirm the Windows-Hello-breaking reset "
                         "non-interactively (for scripts)")
    args = ap.parse_args()

    if args.psk_file and args.zero:
        sys.exit("--psk-file and --zero are mutually exclusive")

    dev = Device()
    try:
        dev.preamble()
        psk_hash = dev.read_psk_hash()
        print(f"sensor PSK hash: {psk_hash.hex()}")

        different = False
        if args.psk_file:
            expected = parse_psk_file(args.psk_file)
            label = f"key file {args.psk_file}"
        elif args.zero:
            expected = ZERO_PSK_HASH
            label = "zero PSK"
        else:
            expected = None
            label = None
            if not args.reset_zero_psk:
                print("no comparison requested (neither --psk-file nor --zero)")

        if expected is not None:
            if psk_hash == expected:
                print(f"SAME: sensor PSK hash matches {label}")
            else:
                different = True
                print(f"DIFFERENT: sensor PSK hash does not match {label}")
                print(f"  expected: {expected.hex()}")
                print(f"  sensor:   {psk_hash.hex()}")

        if not args.reset_zero_psk:
            if different:
                sys.exit(1)
            return

        # Explicit, consent-gated destructive action.
        if psk_hash == ZERO_PSK_HASH:
            print("Sensor already uses the all-zero PSK; nothing to write.")
            print("Note: with this key Windows Hello pairing is already "
                  "invalidated.")
            return

        if not confirm_break_windows_hello(args.consent):
            sys.exit(2)

        dev.write_zero_psk()
        new_hash = dev.read_psk_hash()
        if new_hash != ZERO_PSK_HASH:
            sys.exit(f"reset failed: PSK hash is now {new_hash.hex()}")
        print("OK: sensor PSK reset to the all-zero PSK.")
        print("Restart fprintd:  sudo systemctl start fprintd")
    finally:
        dev.close()


if __name__ == "__main__":
    main()
