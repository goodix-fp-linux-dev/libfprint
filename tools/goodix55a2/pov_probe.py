#!/usr/bin/env python3
"""Read-only probe for Goodix GF3206 (27c6:55a2) Power-On Verification (POV).

Queries only non-destructive status commands discovered in Wbdi.dll:
  - 0xA8 (00)     : firmware version string
  - 0xAE (00)     : MCU state / status probe
  - 0xD6 (00 00)  : PovImageCheck (returns 0xff when no POV image is stored)

Does NOT write 0xAC (McuSetPovCfg), does NOT reset the sensor, and does NOT
touch the PSK. Pass --try-d2 only when 0xD6 indicates a POV image is present
and after a TLS session has been established (otherwise 0xD2 may wait/fail).

Stop fprintd before running:
  sudo systemctl stop fprintd
  sudo python3 tools/goodix55a2/pov_probe.py
  sudo systemctl start fprintd
"""

import argparse
import sys

import goodix55a2_device as g


def main():
    ap = argparse.ArgumentParser(description="Read-only GF3206 POV probe")
    ap.add_argument(
        "--try-d2",
        action="store_true",
        help="Also send 0xD2 (McuGetPovImage, payload 00 00) if 0xD6 != 0xff",
    )
    ap.add_argument(
        "--raw-d2",
        action="store_true",
        help="Force sending 0xD2 even if 0xD6 returns 0xff (diagnostic only)",
    )
    args = ap.parse_args()

    dev = g.Device()
    try:
        dev.preamble()

        try:
            fw = dev.rpc(0xA8, b"\x00")
            fw_str = fw.split(b"\x00", 1)[0].decode("ascii", errors="replace")
            print(f"0xA8 fw            : {fw_str} (raw={fw.hex()})")
        except Exception as e:
            print(f"0xA8 fw            : ERROR {e}")

        try:
            ae = dev.rpc(0xAE, b"\x00")
            print(f"0xAE query(00)     : len={len(ae)} data={ae.hex()}")
        except Exception as e:
            print(f"0xAE query(00)     : ERROR {e}")

        d6 = None
        try:
            d6 = dev.rpc(0xD6, b"\x00\x00")
            note = " (no POV image)" if d6 == b"\xff" else " (NON-EMPTY - POV IMAGE MAY BE PRESENT!)"
            print(f"0xD6 PovImageCheck : len={len(d6)} data={d6.hex()}{note}")
        except Exception as e:
            print(f"0xD6 PovImageCheck : ERROR {e}")

        if args.raw_d2 or (args.try_d2 and d6 is not None and d6 != b"\xff"):
            print("Sending 0xD2 McuGetPovImage (00 00)...")
            try:
                dev._write(g.pack(g.proto(0xD2, b"\x00\x00")))
                for i in range(4):
                    pkt = dev._read_pack(timeout_ms=1000)
                    print(f"  reply[{i}]: len={len(pkt)} head={pkt[:24].hex()}")
            except Exception as e:
                print(f"  0xD2 read ended: {e}")

    finally:
        dev.close()

    return 0


if __name__ == "__main__":
    sys.exit(main())
