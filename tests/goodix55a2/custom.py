#!/usr/bin/python3
"""Pre-TLS command replay/characterization test for the Goodix 55a2 (27c6:55a2).

Runs under umockdev against the finger-absent ``custom.pcapng`` (the setup
sequence recorded from a real GF3206, truncated just before the ``0xd0``
TLS-connect command). It deliberately does NOT open the full libfprint device:
the driver's open state machine proceeds into a TLS-PSK handshake whose fresh
randoms cannot replay from a pcap. Instead this drives the plaintext command
channel directly and pins the deterministic pre-TLS contract:

    preamble -> firmware version (0xa8)
             -> preset-PSK hash read (0xe4)
             -> reset (0xa2)
             -> OTP read (0xa6)

Each RPC is one 64-byte padded OUT packet followed by an ACK (0xb0) and a
response packet. Requires pyusb and the umockdev-replayed device.
"""

import sys

try:
    import usb.core
    import usb.util
except ImportError:
    # umockdev-test.py propagates a 77 from the custom script as a meson skip.
    print("pyusb is required for the goodix55a2 pre-TLS replay test",
          file=sys.stderr)
    sys.exit(77)

VID, PID = 0x27C6, 0x55A2
EP_IN, EP_OUT = 0x82, 0x01
# Must match the C driver's transfer length: umockdev pairs URBs including
# their buffer length, and the recording's IN submissions are 32768 bytes.
READ_SIZE = 32768
TIMEOUT_MS = 5000

ZERO_PSK_HASH = bytes.fromhex(
    "81b8ff490612022a121a9449ee3aad27"
    "92f32b9f3141182cd01019945ee50361"
)

# cmd, payload, and a substring the response payload must contain (or b"").
RPCS = [
    (0xA8, bytes([0x00, 0x00]), b"GF3206"),
    (0xE4, bytes([0x07, 0x00, 0x02, 0xBB, 0x00, 0x00, 0x00, 0x00]),
     ZERO_PSK_HASH),
    (0xA2, bytes([0x05, 0x14]), b""),
    (0xA6, bytes([0x00, 0x00]), b""),
]


def sum8(data):
    return sum(data) & 0xFF


def build_packet(cmd, payload):
    """Return one padded outer packet for cmd/payload (mirrors the C driver)."""
    length = len(payload) + 1
    inner = bytes([cmd, length & 0xFF, (length >> 8) & 0xFF]) + payload
    inner += bytes([(0xAA - sum8(inner)) & 0xFF])

    outer_len = len(inner)
    hdr = bytes([0xA0, outer_len & 0xFF, (outer_len >> 8) & 0xFF])
    hdr += bytes([sum8(hdr)])
    pkt = hdr + inner
    return pkt + bytes(64 - len(pkt) % 64) if len(pkt) % 64 else pkt


def read_packet(dev):
    data = bytes(dev.read(EP_IN, READ_SIZE, TIMEOUT_MS))
    assert len(data) >= 4 and data[0] == 0xA0, "bad outer packet: %r" % data[:8]
    assert sum8(data[:3]) == data[3], "bad outer checksum"
    inner_len = data[1] | (data[2] << 8)
    assert len(data) >= 4 + inner_len, "short outer packet"
    inner = data[4:4 + inner_len]
    plen = inner[1] | (inner[2] << 8)
    cksum_idx = 2 + plen
    assert inner[cksum_idx] == (0xAA - sum8(inner[:cksum_idx])) & 0xFF, \
        "bad inner checksum"
    return inner[0], inner[3:2 + plen]


def main():
    dev = usb.core.find(idVendor=VID, idProduct=PID)
    assert dev is not None, "Goodix 27c6:55a2 not found in mock environment"

    # Avoid set_configuration()/kernel-driver calls: they are the operations
    # that confuse umockdev for raw pyusb drivers.
    try:
        if dev.is_kernel_driver_active(0):
            dev.detach_kernel_driver(0)
    except (NotImplementedError, usb.core.USBError):
        pass
    usb.util.claim_interface(dev, 0)

    try:
        # NOP preamble: proto(0x00, four zero bytes) with the magic 0x88
        # checksum byte; the firmware sends no reply to it.
        preamble = bytearray(build_packet(0x00, bytes(4)))
        # The firmware expects the NOP preamble's inner checksum byte to be the
        # magic 0x88. Inner is 8 bytes after the 4-byte outer header, so its
        # checksum sits at outer offset 11.
        preamble[11] = 0x88
        dev.write(EP_OUT, bytes(preamble), TIMEOUT_MS)

        for cmd, payload, must_contain in RPCS:
            dev.write(EP_OUT, build_packet(cmd, payload), TIMEOUT_MS)

            ack_cmd, ack_payload = read_packet(dev)
            assert ack_cmd == 0xB0, "expected ACK, got 0x%02x" % ack_cmd
            assert ack_payload and ack_payload[0] == cmd, \
                "ACK for wrong command: %r" % ack_payload

            resp_cmd, resp_payload = read_packet(dev)
            assert resp_cmd == cmd, \
                "response cmd 0x%02x != 0x%02x" % (resp_cmd, cmd)
            if must_contain:
                assert must_contain in resp_payload, \
                    "expected %r in response for 0x%02x, got %s" % (
                        must_contain, cmd, resp_payload.hex())
            print("  ok: cmd 0x%02x (%d response bytes)" %
                  (cmd, len(resp_payload)))

        print("PASS: goodix55a2 pre-TLS setup sequence replays correctly")
    finally:
        usb.util.release_interface(dev, 0)


if __name__ == "__main__":
    try:
        main()
    except Exception:
        import traceback
        traceback.print_exc()
        sys.exit(1)
