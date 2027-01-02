#!/usr/bin/env python3
"""Provision a Goodix GF3206 (27c6:55a2) with the all-zero PSK.

This is the explicit, one-time alternative to the driver's old implicit
behaviour: the libfprint driver itself never writes the PSK and refuses
to open a sensor holding a different one. Writing the zero PSK makes
the sensor usable with the zero-PSK TLS session, but it overwrites the
existing PSK, so Windows Hello will no longer pair with the sensor.

Run with fprintd stopped:

    sudo systemctl stop fprintd
    sudo ./provision_zero_psk.py --check-only            # report only
    sudo ./provision_zero_psk.py --write-zero-psk        # actually write
    sudo systemctl start fprintd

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


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--check-only", action="store_true",
                    help="only report the provisioned PSK hash (default)")
    ap.add_argument("--write-zero-psk", action="store_true",
                    help="overwrite the sensor PSK with the all-zero PSK")
    ap.add_argument("--yes", action="store_true",
                    help="do not ask for interactive confirmation")
    args = ap.parse_args()

    if args.check_only and args.write_zero_psk:
        sys.exit("--check-only and --write-zero-psk are mutually exclusive")

    dev = Device()
    try:
        dev.preamble()
        psk_hash = dev.read_psk_hash()
        print(f"sensor PSK hash: {psk_hash.hex()}")
        if psk_hash == ZERO_PSK_HASH:
            print("sensor already uses the zero PSK; nothing to do")
            return

        if not args.write_zero_psk:
            print("sensor is not provisioned with the zero PSK; the driver "
                  "will refuse to open it. Re-run with --write-zero-psk to "
                  "provision it, or recover and supply its Windows PSK "
                  "instead (see recover_windows_psk.py).")
            sys.exit(1)

        print("\nWARNING: this overwrites the sensor's existing PSK.\n"
              "Windows Hello will no longer pair with this sensor.\n"
              "The sensor will use the well-known all-zero PSK afterwards.")
        if not args.yes:
            if input("Type WRITE to continue: ").strip() != "WRITE":
                sys.exit("aborted")

        dev.write_zero_psk()
        psk_hash = dev.read_psk_hash()
        if psk_hash != ZERO_PSK_HASH:
            sys.exit(f"provisioning failed: PSK hash is now {psk_hash.hex()}")
        print("sensor provisioned with the zero PSK; restart fprintd to use it")
    finally:
        dev.close()


if __name__ == "__main__":
    main()
