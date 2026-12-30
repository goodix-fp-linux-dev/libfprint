#!/usr/bin/env python3
"""Read-only diagnostic: compare a Goodix GF3206 (27c6:55a2) sensor's
provisioned PSK hash against a key file's PMK hash or the zero PSK.

This only sends the preset-PSK read command (0xe4, TLV 0xbb020007) — it
does not start a TLS session and does not write anything to the sensor.

Run with fprintd stopped:

    sudo systemctl stop fprintd
    sudo ./check_psk.py                       # report the sensor's PSK hash
    sudo ./check_psk.py --psk-file /etc/goodix55a2/psk.hex  # SAME/DIFFERENT
    sudo ./check_psk.py --zero                # compare against zero PSK
    sudo systemctl start fprintd

Exits 0 if the hashes match (SAME), 1 if they differ (DIFFERENT).
Requires python-pyusb.
"""

import argparse
import sys

try:
    from goodix55a2_device import ZERO_PSK_HASH, Device
except ImportError:
    import os
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from goodix55a2_device import ZERO_PSK_HASH, Device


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


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--psk-file", metavar="PATH",
                    help="compare against the PMK hash in this psk.hex file")
    ap.add_argument("--zero", action="store_true",
                    help="compare against the all-zero PSK hash")
    args = ap.parse_args()

    if args.psk_file and args.zero:
        sys.exit("--psk-file and --zero are mutually exclusive")

    dev = Device()
    try:
        dev.preamble()
        psk_hash = dev.read_psk_hash()
        print(f"sensor PSK hash: {psk_hash.hex()}")

        if args.psk_file:
            expected = parse_psk_file(args.psk_file)
            label = f"key file {args.psk_file}"
        elif args.zero:
            expected = ZERO_PSK_HASH
            label = "zero PSK"
        else:
            print("no comparison requested (neither --psk-file nor --zero)")
            return

        if psk_hash == expected:
            print(f"SAME: sensor PSK hash matches {label}")
            return
        print(f"DIFFERENT: sensor PSK hash does not match {label}")
        print(f"  expected: {expected.hex()}")
        print(f"  sensor:   {psk_hash.hex()}")
        sys.exit(1)
    finally:
        dev.close()


if __name__ == "__main__":
    main()
