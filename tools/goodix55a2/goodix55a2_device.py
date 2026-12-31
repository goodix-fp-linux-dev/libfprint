"""Minimal USB framing for talking to a Goodix GF3206 (27c6:55a2).

Only the pre-TLS commands needed for PSK provisioning/recovery are
supported here: firmware read is not required, and no TLS session is
started. The framing mirrors libfprint/drivers/goodix55a2.c.
"""

import struct

import usb
import usb.core
import usb.util

VID, PID = 0x27C6, 0x55A2

F_MSG, C_ACK = 0xA0, 0xB0
ZERO_PSK_HASH = bytes.fromhex(
    "81b8ff490612022a121a9449ee3aad2792f32b9f3141182cd01019945ee50361")
# White-box blob that provisions the all-zero PSK (the same bytes the
# former in-driver provisioning used; see the provisioning tool).
ZERO_PSK_WB = bytes.fromhex(
    "ec35ae3abb45ed3f12c4751f1e5c2cc05b3c5452e9104d9f2a3118644f37a04b"
    "6fd66b1d97cf80f1345f76c84f03ff30bb51bf308f2a9875c41e6592cd2a2f9e"
    "60809b17b5316037b69bb2fa5d4c8ac31edb3394046ec06bbdacc57da6a756c5")
PSK_ID_PAYLOAD = bytes.fromhex(
    "020001bb" "0e000000" "4141414142424242434343434444")
PSK_WRITE_PAYLOAD = bytes.fromhex("030001bb60000000") + ZERO_PSK_WB

TLV_PSK_HASH = 0xBB020007   # PMK hash of the provisioned PSK
TLV_PSK_BLOB = 0xBB010002   # PSK sealed with DPAPI by the Windows driver

C_PSK_W, C_PSK_R = 0xE0, 0xE4


def pack(payload, flags=F_MSG):
    hdr = struct.pack("<BH", flags, len(payload))
    return hdr + bytes([sum(hdr) & 0xFF]) + payload


def unpack(data, flags):
    if len(data) < 4 or data[0] != flags or sum(data[:3]) & 0xFF != data[3]:
        raise IOError(f"bad pack {data[:8].hex()}")
    return data[4:4 + struct.unpack("<H", data[1:3])[0]]


def proto(cmd, payload):
    body = struct.pack("<BH", cmd, len(payload) + 1) + payload
    return body + bytes([(0xAA - sum(body)) & 0xFF])


def unproto(data, cmd):
    length = struct.unpack("<H", data[1:3])[0]
    if data[0] != cmd or data[2 + length] != (0xAA - sum(data[:2 + length])) & 0xFF:
        raise IOError(f"bad reply for {cmd:#x}: {data[:8].hex()}")
    return data[3:2 + length]


def _bulk_endpoints(dev):
    cfg = dev.get_active_configuration()
    bulk_in = bulk_out = None
    for intf in cfg:
        for ep in intf:
            if (ep.bmAttributes & 0x03) != 0x02:  # bulk only
                continue
            if usb.util.endpoint_direction(ep.bEndpointAddress) == usb.util.ENDPOINT_IN:
                bulk_in = ep.bEndpointAddress
            else:
                bulk_out = ep.bEndpointAddress
    if bulk_in is None or bulk_out is None:
        raise IOError("GF3206 bulk endpoints not found")
    return bulk_in, bulk_out


class Device:
    """One GF3206 in its pre-TLS (command) mode. Stop fprintd first."""

    def __init__(self):
        dev = usb.core.find(idVendor=VID, idProduct=PID)
        if dev is None:
            raise IOError("Goodix 27c6:55a2 not found")
        self.dev = dev
        if dev.is_kernel_driver_active(0):
            dev.detach_kernel_driver(0)
        try:
            dev.get_active_configuration()
        except usb.core.USBError:
            dev.set_configuration()
        self.bulk_in, self.bulk_out = _bulk_endpoints(dev)
        self._drain()

    def close(self):
        usb.util.dispose_resources(self.dev)

    def _drain(self, timeout_ms=50):
        try:
            while True:
                self.dev.read(self.bulk_in, 0x10000, timeout_ms)
        except usb.core.USBTimeoutError:
            pass

    def _write(self, data):
        if len(data) % 64:
            data += bytes(64 - len(data) % 64)
        for i in range(0, len(data), 64):
            self.dev.write(self.bulk_out, data[i:i + 64], 2000)

    def _read_pack(self, timeout_ms=3000):
        buf = self.dev.read(self.bulk_in, 0x10000, timeout_ms).tobytes()
        while len(buf) < 4:
            buf += self.dev.read(self.bulk_in, 0x10000, timeout_ms).tobytes()
        need = 4 + struct.unpack_from("<H", buf, 1)[0]
        while len(buf) < need:
            buf += self.dev.read(self.bulk_in, 0x10000, timeout_ms).tobytes()
        return buf[:need]

    def preamble(self):
        """NOP preamble the firmware expects before the first command."""
        self._write(pack(proto(0x00, bytes(4))[:-1] + b"\x88"))
        self._drain()

    def rpc(self, cmd, payload):
        """Send a command, verify its ACK, return the reply payload."""
        self._write(pack(proto(cmd, payload)))
        ack = unproto(unpack(self._read_pack(), F_MSG), C_ACK)
        if ack[0] != cmd:
            raise IOError(f"ack mismatch {ack.hex()} for {cmd:#x}")
        return unproto(unpack(self._read_pack(), F_MSG), cmd)

    def read_tlv(self, flags):
        """Read one preset-PSK TLV (status, flags, length, data)."""
        payload = self.rpc(C_PSK_R, struct.pack("<II", flags, 0))
        if len(payload) < 9:
            raise IOError(f"PSK read 0x{flags:08x}: short reply {payload.hex()}")
        rflags, length = struct.unpack_from("<II", payload, 1)
        if payload[0] != 0 or rflags != flags or len(payload) < 9 + length:
            raise IOError(
                f"PSK read 0x{flags:08x} failed (status 0x{payload[0]:02x}, "
                f"flags 0x{rflags:08x}, {len(payload)} bytes)")
        return payload[9:9 + length]

    def read_psk_hash(self):
        return self.read_tlv(TLV_PSK_HASH)

    def read_psk_blob(self):
        return self.read_tlv(TLV_PSK_BLOB)

    def write_zero_psk(self):
        """Provision the all-zero PSK. This overwrites any existing PSK."""
        r = self.rpc(C_PSK_W, PSK_ID_PAYLOAD)
        if r[0] != 0:
            raise IOError(f"PSK id write failed (status 0x{r[0]:02x})")
        r = self.rpc(C_PSK_W, PSK_WRITE_PAYLOAD)
        if r[0] != 0:
            raise IOError(f"PSK write failed (status 0x{r[0]:02x})")
