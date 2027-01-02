/*
 * Goodix GF3206 (27c6:55a2) PSK provisioning utility.
 *
 * Standalone, synchronous libusb port of tools/goodix55a2/goodix55a2_device.py
 * and check_psk.py / provision_zero_psk.py. Only the pre-TLS preset-PSK
 * commands (0xe4 read, 0xe0 write) are used; no TLS session is started.
 *
 * The libfprint driver itself never writes the PSK. This tool is the explicit,
 * out-of-band provisioning path and must be run as root with fprintd stopped:
 *
 *     # Read-only diagnostics (fprintd may stay running for status? No:
 *     # this tool opens the USB device directly, so stop fprintd first):
 *     sudo systemctl stop fprintd
 *     sudo goodix55a2-psk-tool status
 *     sudo goodix55a2-psk-tool check --zero
 *     sudo goodix55a2-psk-tool check --psk-file /etc/goodix55a2/psk.hex
 *     sudo goodix55a2-psk-tool reset-zero-psk
 *     sudo systemctl start fprintd
 *
 *     # Or the seamless path with fprintd left running: arm a one-shot,
 *     # consent-checked token; the driver then resets the PSK in-process
 *     # during the next fingerprint authentication:
 *     sudo goodix55a2-psk-tool request-reset
 *
 * reset-zero-psk overwrites the sensor PSK with the well-known all-zero PSK;
 * this BREAKS Windows Hello pairing. Both reset paths require an explicit
 * warning and either typing the confirmation phrase or passing the consent
 * flag. The request-reset path only writes a root-only token; the actual PSK
 * write is performed by the libfprint driver after it validates and consumes
 * that token.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <libusb-1.0/libusb.h>

#include "goodix55a2-psk-provision.h"

/* Default key file the driver reads when GOODIX55A2_PSK_FILE is unset. */
#define DEFAULT_PSK_FILE "/etc/goodix55a2/psk.hex"

#define VID 0x27c6
#define PID 0x55a2

#define F_MSG 0xa0
#define C_ACK 0xb0
#define C_PSK_W 0xe0
#define C_PSK_R 0xe4

#define TLV_PSK_HASH 0xbb020007u

#define USB_TIMEOUT_MS 3000
#define USB_READ_SIZE 0x10000

/* PMK hash of the well-known all-zero PSK. */
static const uint8_t ZERO_PSK_HASH[32] = {
    0x81, 0xb8, 0xff, 0x49, 0x06, 0x12, 0x02, 0x2a,
    0x12, 0x1a, 0x94, 0x49, 0xee, 0x3a, 0xad, 0x27,
    0x92, 0xf3, 0x2b, 0x9f, 0x31, 0x41, 0x18, 0x2c,
    0xd0, 0x10, 0x19, 0x94, 0x5e, 0xe5, 0x03, 0x61,
};

/* White-box blob that provisions the all-zero PSK (same bytes the former
 * in-driver provisioning and provision_zero_psk.py use). */
static const char ZERO_PSK_WB_HEX[] =
    "ec35ae3abb45ed3f12c4751f1e5c2cc05b3c5452e9104d9f2a3118644f37a04b"
    "6fd66b1d97cf80f1345f76c84f03ff30bb51bf308f2a9875c41e6592cd2a2f9e"
    "60809b17b5316037b69bb2fa5d4c8ac31edb3394046ec06bbdacc57da6a756c5";

/* 02 00 01 bb 0e 00 00 00 + ASCII "AAAABBBBCCCCDDDD" (22 bytes). */
static const uint8_t PSK_ID_PAYLOAD[] = {
    0x02, 0x00, 0x01, 0xbb, 0x0e, 0x00, 0x00, 0x00,
    'A', 'A', 'A', 'A', 'B', 'B', 'B', 'B',
    'C', 'C', 'C', 'C', 'D', 'D',
};

/* 03 00 01 bb 60 00 00 00, followed by the 96-byte white-box blob
 * (0x60 = 96, matching the length field). */
#define ZERO_PSK_WB_LEN 96
static const uint8_t PSK_WRITE_PREFIX[8] = {
    0x03, 0x00, 0x01, 0xbb, 0x60, 0x00, 0x00, 0x00,
};

#define CONSENT_PHRASE "BREAK WINDOWS HELLO"
#define CONSENT_FLAG "--i-understand-windows-hello-will-stop-working"
#define CONSENT_FLAG_ALT "--yes-i-understand-windows-hello-will-stop-working"

struct psk_dev {
    libusb_device_handle *h;
    int iface;
    uint8_t ep_in;
    uint8_t ep_out;
};

static uint8_t
sum8 (const uint8_t *p, size_t n)
{
    unsigned s = 0;
    for (size_t i = 0; i < n; i++)
        s += p[i];
    return (uint8_t) (s & 0xff);
}

static int
hex_nibble (char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int
hex_decode (const char *hex, uint8_t *out, size_t out_len)
{
    if (strlen (hex) != out_len * 2)
        return -1;
    for (size_t i = 0; i < out_len; i++) {
        int hi = hex_nibble (hex[2 * i]);
        int lo = hex_nibble (hex[2 * i + 1]);
        if (hi < 0 || lo < 0)
            return -1;
        out[i] = (uint8_t) ((hi << 4) | lo);
    }
    return 0;
}

static void
print_hex (const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        printf ("%02x", p[i]);
    printf ("\n");
}

/* Outer packet: A0 len16 hdr_cksum + inner. Returns malloc'd buffer. */
static uint8_t *
pack (const uint8_t *inner, size_t inner_len, size_t *out_len)
{
    uint8_t *p = malloc (4 + inner_len);
    if (!p)
        return NULL;
    p[0] = F_MSG;
    p[1] = (uint8_t) (inner_len & 0xff);
    p[2] = (uint8_t) ((inner_len >> 8) & 0xff);
    p[3] = sum8 (p, 3);
    memcpy (p + 4, inner, inner_len);
    *out_len = 4 + inner_len;
    return p;
}

/* Inner command: cmd len16 payload... checksum. Returns malloc'd buffer. */
static uint8_t *
proto (uint8_t cmd, const uint8_t *payload, size_t plen, size_t *out_len)
{
    size_t body = 3 + plen;          /* cmd + len field + payload */
    uint8_t *p = malloc (body + 1);  /* trailing checksum */
    if (!p)
        return NULL;
    p[0] = cmd;
    p[1] = (uint8_t) ((plen + 1) & 0xff);
    p[2] = (uint8_t) (((plen + 1) >> 8) & 0xff);
    if (plen)
        memcpy (p + 3, payload, plen);
    p[body] = (uint8_t) ((0xAA - sum8 (p, body)) & 0xff);
    *out_len = body + 1;
    return p;
}

static int
bulk_write_all (struct psk_dev *d, const uint8_t *data, size_t len)
{
    /* Pad to a 64-byte boundary and submit in 64-byte transfers. */
    size_t padded = (len + 63) & ~(size_t) 63;
    uint8_t *buf = calloc (1, padded);
    if (!buf)
        return LIBUSB_ERROR_NO_MEM;
    memcpy (buf, data, len);

    int rc = 0;
    for (size_t off = 0; off < padded; off += 64) {
        int written = 0;
        int r = libusb_bulk_transfer (d->h, d->ep_out, buf + off, 64,
                                      &written, USB_TIMEOUT_MS);
        if (r != 0) {
            fprintf (stderr, "USB write failed: %s\n",
                     libusb_error_name (r));
            rc = r;
            break;
        }
    }
    free (buf);
    return rc;
}

/* Read one outer packet, accumulating transfers until its declared length
 * is present. Returns a malloc'd buffer of exactly the packet length. */
static uint8_t *
read_pack (struct psk_dev *d, size_t *out_len)
{
    uint8_t tmp[USB_READ_SIZE];
    size_t cap = USB_READ_SIZE;
    uint8_t *buf = malloc (cap);
    if (!buf)
        return NULL;
    size_t len = 0;

    for (int tries = 0; tries < 20; tries++) {
        int n = 0;
        int r = libusb_bulk_transfer (d->h, d->ep_in, tmp, sizeof tmp,
                                      &n, USB_TIMEOUT_MS);
        if (r == LIBUSB_ERROR_TIMEOUT)
            break;
        if (r != 0) {
            fprintf (stderr, "USB read failed: %s\n",
                     libusb_error_name (r));
            free (buf);
            return NULL;
        }
        if (len + (size_t) n > cap) {
            cap = (len + (size_t) n) * 2;
            uint8_t *nb = realloc (buf, cap);
            if (!nb) {
                free (buf);
                return NULL;
            }
            buf = nb;
        }
        memcpy (buf + len, tmp, (size_t) n);
        len += (size_t) n;

        if (len >= 4) {
            size_t need = 4 + (size_t) buf[1] + ((size_t) buf[2] << 8);
            if (len >= need) {
                uint8_t *out = malloc (need ? need : 1);
                if (!out) {
                    free (buf);
                    return NULL;
                }
                memcpy (out, buf, need);
                free (buf);
                *out_len = need;
                return out;
            }
        }
    }

    fprintf (stderr, "short or malformed PSK reply (%zu bytes)\n", len);
    free (buf);
    return NULL;
}

/* Validate outer + inner framing and return a malloc'd inner payload. */
static uint8_t *
unproto_packet (const uint8_t *outer, size_t outer_len, uint8_t expect_cmd,
                size_t *payload_len)
{
    if (outer_len < 4 || outer[0] != F_MSG ||
        sum8 (outer, 3) != outer[3]) {
        fprintf (stderr, "bad outer packet framing\n");
        return NULL;
    }

    size_t inner_len = (size_t) outer[1] | ((size_t) outer[2] << 8);
    if (outer_len < 4 + inner_len || inner_len < 4) {
        fprintf (stderr, "short outer packet\n");
        return NULL;
    }

    const uint8_t *inner = outer + 4;
    if (inner[0] != expect_cmd) {
        fprintf (stderr,
                 "unexpected inner command 0x%02x (want 0x%02x)\n",
                 inner[0], expect_cmd);
        return NULL;
    }

    /* inner[1..2] = payload length + 1; checksum sits at 2 + that value. */
    size_t plen_field = (size_t) inner[1] | ((size_t) inner[2] << 8);
    size_t cksum_idx = 2 + plen_field;
    if (plen_field < 1 || cksum_idx >= inner_len ||
        inner[cksum_idx] !=
            (uint8_t) (0xAA - sum8 (inner, cksum_idx))) {
        fprintf (stderr, "bad inner checksum\n");
        return NULL;
    }

    size_t data_len = plen_field - 1;
    if (3 + data_len > cksum_idx) {
        fprintf (stderr, "inner length mismatch\n");
        return NULL;
    }

    uint8_t *data = malloc (data_len ? data_len : 1);
    if (!data)
        return NULL;
    memcpy (data, inner + 3, data_len);
    *payload_len = data_len;
    return data;
}

/* Send one command, verify its ACK, return the malloc'd response payload. */
static uint8_t *
rpc (struct psk_dev *d, uint8_t cmd, const uint8_t *payload, size_t plen,
     size_t *rlen)
{
    size_t ilen = 0, olen = 0;
    uint8_t *inner = proto (cmd, payload, plen, &ilen);
    uint8_t *pkt = inner ? pack (inner, ilen, &olen) : NULL;
    free (inner);
    if (!pkt)
        return NULL;

    if (bulk_write_all (d, pkt, olen) != 0) {
        free (pkt);
        return NULL;
    }
    free (pkt);

    size_t ack_len = 0;
    uint8_t *ack_pkt = read_pack (d, &ack_len);
    if (!ack_pkt)
        return NULL;

    size_t ack_pl_len = 0;
    uint8_t *ack = unproto_packet (ack_pkt, ack_len, C_ACK, &ack_pl_len);
    free (ack_pkt);
    if (!ack || ack_pl_len < 1 || ack[0] != cmd) {
        fprintf (stderr, "ACK mismatch for command 0x%02x\n", cmd);
        free (ack);
        return NULL;
    }
    free (ack);

    size_t resp_len = 0;
    uint8_t *resp_pkt = read_pack (d, &resp_len);
    if (!resp_pkt)
        return NULL;
    uint8_t *resp = unproto_packet (resp_pkt, resp_len, cmd, rlen);
    free (resp_pkt);
    return resp;
}

static int
drain (struct psk_dev *d)
{
    uint8_t tmp[USB_READ_SIZE];
    for (;;) {
        int n = 0;
        int r = libusb_bulk_transfer (d->h, d->ep_in, tmp, sizeof tmp,
                                      &n, 50);
        if (r == LIBUSB_ERROR_TIMEOUT)
            return 0;
        if (r != 0)
            return r;
    }
}

static int
open_device (struct psk_dev *d)
{
    libusb_device **devs = NULL;
    ssize_t n = libusb_get_device_list (NULL, &devs);
    if (n < 0)
        return (int) n;

    libusb_device *found = NULL;
    for (ssize_t i = 0; i < n && !found; i++) {
        struct libusb_device_descriptor desc;
        if (libusb_get_device_descriptor (devs[i], &desc) == 0 &&
            desc.idVendor == VID && desc.idProduct == PID)
            found = devs[i];
    }
    if (!found) {
        libusb_free_device_list (devs, 1);
        fprintf (stderr,
                 "Goodix 27c6:55a2 (GF3206) not found. Is it connected?\n");
        return LIBUSB_ERROR_NO_DEVICE;
    }

    int rc = libusb_open (found, &d->h);
    libusb_free_device_list (devs, 1);
    if (rc != 0) {
        fprintf (stderr, "Could not open device: %s\n"
                         "Stop fprintd first:  sudo systemctl stop fprintd\n",
                 libusb_error_name (rc));
        return rc;
    }

    d->iface = 0;
    if (libusb_kernel_driver_active (d->h, d->iface) == 1)
        libusb_detach_kernel_driver (d->h, d->iface);

    rc = libusb_claim_interface (d->h, d->iface);
    if (rc != 0) {
        fprintf (stderr, "Could not claim interface 0: %s\n"
                         "Stop fprintd first:  sudo systemctl stop fprintd\n",
                 libusb_error_name (rc));
        libusb_close (d->h);
        d->h = NULL;
        return rc;
    }

    struct libusb_config_descriptor *cfg = NULL;
    libusb_get_active_config_descriptor (libusb_get_device (d->h), &cfg);
    d->ep_in = d->ep_out = 0;
    if (cfg) {
        for (int i = 0;
             i < cfg->bNumInterfaces && !(d->ep_in && d->ep_out); i++) {
            const struct libusb_interface_descriptor *alt =
                &cfg->interface[i].altsetting[0];
            for (int e = 0; e < alt->bNumEndpoints; e++) {
                const struct libusb_endpoint_descriptor *ep =
                    &alt->endpoint[e];
                if ((ep->bmAttributes & 0x03) != LIBUSB_TRANSFER_TYPE_BULK)
                    continue;
                if (ep->bEndpointAddress & LIBUSB_ENDPOINT_IN)
                    d->ep_in = ep->bEndpointAddress;
                else
                    d->ep_out = ep->bEndpointAddress;
            }
        }
        libusb_free_config_descriptor (cfg);
    }
    if (!d->ep_in || !d->ep_out) {
        fprintf (stderr, "GF3206 bulk endpoints not found\n");
        libusb_release_interface (d->h, d->iface);
        libusb_close (d->h);
        d->h = NULL;
        return LIBUSB_ERROR_NOT_FOUND;
    }

    drain (d);

    /* NOP preamble: proto(0x00, four zero bytes) with the final checksum
     * byte replaced by the firmware-magic 0x88. */
    size_t plen = 0, olen = 0;
    static const uint8_t zeros[4] = { 0, 0, 0, 0 };
    uint8_t *inner = proto (0x00, zeros, sizeof zeros, &plen);
    if (!inner)
        return LIBUSB_ERROR_NO_MEM;
    inner[plen - 1] = 0x88;
    uint8_t *pkt = pack (inner, plen, &olen);
    free (inner);
    if (!pkt)
        return LIBUSB_ERROR_NO_MEM;
    rc = bulk_write_all (d, pkt, olen);
    free (pkt);
    if (rc != 0)
        return rc;

    drain (d);
    return 0;
}

static void
close_device (struct psk_dev *d)
{
    if (d->h) {
        libusb_release_interface (d->h, d->iface);
        libusb_attach_kernel_driver (d->h, d->iface);
        libusb_close (d->h);
        d->h = NULL;
    }
}

/* Read one preset-PSK TLV: response is status, flags, length, data. */
static int
read_tlv (struct psk_dev *d, uint32_t flags, uint8_t *out, size_t out_max,
          size_t *out_len)
{
    uint8_t req[8];
    req[0] = (uint8_t) flags;
    req[1] = (uint8_t) (flags >> 8);
    req[2] = (uint8_t) (flags >> 16);
    req[3] = (uint8_t) (flags >> 24);
    req[4] = req[5] = req[6] = req[7] = 0;

    size_t rlen = 0;
    uint8_t *r = rpc (d, C_PSK_R, req, sizeof req, &rlen);
    if (!r)
        return -1;

    if (rlen < 9 || r[0] != 0) {
        fprintf (stderr,
                 "PSK read 0x%08x failed (status 0x%02x, %zu bytes)\n",
                 flags, rlen ? r[0] : 0, rlen);
        free (r);
        return -1;
    }

    uint32_t rflags = (uint32_t) r[1] | ((uint32_t) r[2] << 8) |
                      ((uint32_t) r[3] << 16) | ((uint32_t) r[4] << 24);
    uint32_t length = (uint32_t) r[5] | ((uint32_t) r[6] << 8) |
                      ((uint32_t) r[7] << 16) | ((uint32_t) r[8] << 24);

    if (rflags != flags || length > out_max || rlen < 9 + length) {
        fprintf (stderr,
                 "PSK TLV 0x%08x malformed (flags 0x%08x, len %u, "
                 "%zu bytes)\n",
                 flags, rflags, length, rlen);
        free (r);
        return -1;
    }

    memcpy (out, r + 9, length);
    *out_len = length;
    free (r);
    return 0;
}

static int
read_hash (struct psk_dev *d, uint8_t hash[32])
{
    size_t len = 0;
    if (read_tlv (d, TLV_PSK_HASH, hash, 32, &len) != 0 || len != 32)
        return -1;
    return 0;
}

static int
write_zero_psk (struct psk_dev *d)
{
    uint8_t wb[ZERO_PSK_WB_LEN];
    if (hex_decode (ZERO_PSK_WB_HEX, wb, sizeof wb) != 0) {
        fprintf (stderr, "internal error: bad white-box blob\n");
        return -1;
    }

    size_t rlen = 0;
    uint8_t *r = rpc (d, C_PSK_W, PSK_ID_PAYLOAD,
                      sizeof PSK_ID_PAYLOAD, &rlen);
    if (!r || rlen < 1 || r[0] != 0) {
        fprintf (stderr, "PSK id write failed\n");
        free (r);
        return -1;
    }
    free (r);

    uint8_t payload[sizeof PSK_WRITE_PREFIX + ZERO_PSK_WB_LEN];
    memcpy (payload, PSK_WRITE_PREFIX, sizeof PSK_WRITE_PREFIX);
    memcpy (payload + sizeof PSK_WRITE_PREFIX, wb, sizeof wb);

    r = rpc (d, C_PSK_W, payload, sizeof payload, &rlen);
    if (!r || rlen < 1 || r[0] != 0) {
        fprintf (stderr, "PSK write failed\n");
        free (r);
        return -1;
    }
    free (r);
    return 0;
}

/* Parse a psk.hex file: line 1 is the 32-byte PSK, line 2 the 32-byte
 * PMK hash. Blank lines and comments are tolerated. Returns the hash. */
static int
parse_psk_file (const char *path, uint8_t hash[32])
{
    FILE *f = fopen (path, "r");
    if (!f) {
        fprintf (stderr, "cannot open %s: %s\n", path, strerror (errno));
        return -1;
    }

    char line[512];
    uint8_t candidates[2][32];
    int found[2] = { 0, 0 };
    int hex_lines = 0;

    while (fgets (line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
            p++;
        if (*p == '\0' || *p == '#')
            continue;

        /* Take the first run of at least 64 hex chars on the line. */
        size_t n = strspn (p, "0123456789abcdefABCDEF");
        if (n < 64)
            continue;

        char hex[65];
        memcpy (hex, p, 64);
        hex[64] = '\0';

        int slot = hex_lines < 2 ? hex_lines : 1;
        if (hex_decode (hex, candidates[slot], 32) == 0)
            found[slot] = 1;
        hex_lines++;
    }
    fclose (f);

    /* Prefer the second hex line (PMK hash); fall back to the first if the
     * file only contains a bare hash. */
    if (found[1]) {
        memcpy (hash, candidates[1], 32);
        return 0;
    }
    if (found[0]) {
        memcpy (hash, candidates[0], 32);
        return 0;
    }

    fprintf (stderr,
             "%s: no 64-hex-char PSK/PMK-hash lines found "
             "(expected PSK then PMK hash)\n", path);
    return -1;
}

static int
confirm_break (int assume_yes)
{
    if (assume_yes) {
        printf ("%s given; proceeding without interactive prompt.\n",
                CONSENT_FLAG);
        return 1;
    }

    printf ("\n"
        "================================================================\n"
        "  WARNING: this will BREAK Windows Hello fingerprint pairing\n"
        "================================================================\n"
        "The sensor currently holds a non-zero PSK, likely paired with\n"
        "Windows. Writing the well-known all-zero PSK overwrites it.\n"
        "Afterwards Windows Hello fingerprint sign-in/enrollment in the\n"
        "dual-boot Windows install will STOP working until re-enrollment\n"
        "(which may rotate the PSK again).\n"
        "\n"
        "If Windows Hello matters, cancel and recover the current PSK\n"
        "read-only with recover_windows_psk.py instead.\n"
        "================================================================\n");

    if (!isatty (STDIN_FILENO)) {
        fprintf (stderr,
                 "\nRefusing to reset: no interactive terminal and %s was\n"
                 "not supplied. Re-run in a terminal, or pass the flag from "
                 "a script.\n", CONSENT_FLAG);
        return 0;
    }

    char answer[64];
    printf ("\nType \"%s\" exactly to overwrite the PSK now, "
             "or press Enter to abort: ", CONSENT_PHRASE);
    fflush (stdout);
    if (!fgets (answer, sizeof answer, stdin))
        return 0;
    answer[strcspn (answer, "\r\n")] = '\0';
    if (strcmp (answer, CONSENT_PHRASE) != 0) {
        printf ("Confirmation did not match; aborted without changes.\n");
        return 0;
    }
    return 1;
}

/* mkdir -p with restrictive 0700 permissions; existing dirs are fine. */
static int
mkdir_private (const char *path)
{
    char tmp[512];
    size_t n = strlen (path);
    if (n == 0 || n >= sizeof tmp)
        return -1;
    memcpy (tmp, path, n + 1);

    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        if (mkdir (tmp, 0700) != 0 && errno != EEXIST)
            return -1;
        *p = '/';
    }
    if (mkdir (tmp, 0700) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

/*
 * Arm the one-shot, consent-checked in-driver reset. This deliberately does
 * NOT touch USB: the running fprintd driver already owns the interface and
 * consumes the token during its next device open, performing the reset over
 * its own GUsb channel.
 */
static int
arm_reset_request (void)
{
    if (geteuid () != 0) {
        fprintf (stderr,
                 "Arming an in-driver reset requires root (sudo); the token "
                 "is created under %s.\n", GOODIX55A2_PSK_RESET_DIR);
        return 2;
    }

    const char *env_psk = getenv ("GOODIX55A2_PSK_FILE");
    const char *active_psk =
        (env_psk && *env_psk) ? env_psk : DEFAULT_PSK_FILE;
    if (access (active_psk, F_OK) == 0) {
        fprintf (stderr,
                 "\nRefusing to arm: %s exists, so the driver runs in "
                 "custom-PSK mode and would not accept a zero-PSK reset "
                 "(it would still expect that file's hash).\n"
                 "Remove or rename the key file (and unset "
                 "GOODIX55A2_PSK_FILE), then arm again. If you need to keep "
                 "the Windows PSK, use recover_windows_psk.py instead.\n\n",
                 active_psk);
        return 2;
    }

    if (mkdir_private (GOODIX55A2_PSK_RESET_DIR) != 0) {
        fprintf (stderr, "cannot create %s: %s\n",
                 GOODIX55A2_PSK_RESET_DIR, strerror (errno));
        return 6;
    }

    char tmp_path[sizeof GOODIX55A2_PSK_RESET_REQUEST_PATH + 8];
    snprintf (tmp_path, sizeof tmp_path, "%s.tmp",
              GOODIX55A2_PSK_RESET_REQUEST_PATH);

    int fd = open (tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        fprintf (stderr, "cannot create %s: %s\n", tmp_path,
                 strerror (errno));
        return 6;
    }

    char body[1024];
    int len = snprintf (body, sizeof body,
        "%s\n"
        "# Goodix GF3206 (27c6:55a2) one-shot zero-PSK reset request.\n"
        "# Created by goodix55a2-psk-tool after explicit administrator "
        "consent.\n"
        "# The fprintd goodix55a2 driver validates the magic token, unlinks "
        "this file before writing, and then writes the zero PSK.\n"
        "created_unix=%lld\n"
        "created_by=goodix55a2-psk-tool\n"
        "consent_phrase=%s\n",
        GOODIX55A2_PSK_RESET_REQUEST_MAGIC,
        (long long) time (NULL), CONSENT_PHRASE);

    if (len < 0 || (size_t) len >= sizeof body) {
        close (fd);
        unlink (tmp_path);
        return 6;
    }

    size_t off = 0;
    while (off < (size_t) len) {
        ssize_t w = write (fd, body + off, (size_t) len - off);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            fprintf (stderr, "write failed: %s\n", strerror (errno));
            close (fd);
            unlink (tmp_path);
            return 6;
        }
        off += (size_t) w;
    }
    if (fchmod (fd, 0600) != 0) {
        /* The open mode already requests 0600; this is best-effort. */
    }
    close (fd);

    if (rename (tmp_path, GOODIX55A2_PSK_RESET_REQUEST_PATH) != 0) {
        fprintf (stderr, "cannot install request file %s: %s\n",
                 GOODIX55A2_PSK_RESET_REQUEST_PATH, strerror (errno));
        unlink (tmp_path);
        return 6;
    }

    printf ("Armed a one-shot in-driver PSK reset:\n  %s\n\n",
            GOODIX55A2_PSK_RESET_REQUEST_PATH);
    printf ("Next steps:\n"
            "  1. Keep fprintd running (it owns the sensor):\n"
            "       sudo systemctl start fprintd\n"
            "  2. Authenticate with a fingerprint (e.g. fprintd-verify).\n"
            "     On the PSK mismatch the driver writes the zero PSK,\n"
            "     verifies the hash, deletes this request, and continues.\n"
            "  3. The request is consumed exactly once; without it the\n"
            "     driver never writes the PSK.\n\n"
            "Reminder: the zero PSK invalidates existing Windows Hello "
            "pairing.\n");
    return 0;
}

static void
usage (const char *argv0)
{
    fprintf (stderr,
        "Usage: %s <command> [options]\n"
        "\n"
        "Commands:\n"
        "  status (default)   print the provisioned PSK PMK hash and classify it\n"
        "  check              same report; compare with --zero or --psk-file\n"
        "  reset-zero-psk     overwrite the PSK directly over USB with the\n"
        "                     well-known zero PSK (stop fprintd first); this\n"
        "                     BREAKS Windows Hello; consent required\n"
        "  request-reset      arm a one-shot in-driver reset: after the same\n"
        "                     consent, writes a root-only token that the running\n"
        "                     fprintd driver consumes during the next fingerprint\n"
        "                     auth, performing the reset in place (no fprintd stop)\n"
        "\n"
        "Options:\n"
        "  --zero                                  compare against the zero PSK hash\n"
        "  --psk-file PATH                         compare against a psk.hex PMK hash\n"
        "  %s\n"
        "                                          non-interactive reset consent\n"
        "  -h, --help                              show this help\n"
        "\n"
        "Exit codes: 0 ok/match/armed (or successful status report), 1 mismatch,\n"
        "2 usage/consent/key-file/arming error, 3 device error, 4 PSK read error,\n"
        "5 reset/verify error, 6 request-file creation error.\n",
        argv0, CONSENT_FLAG);
}

int
main (int argc, char **argv)
{
    if (argc >= 2 &&
        (!strcmp (argv[1], "-h") || !strcmp (argv[1], "--help"))) {
        usage (argv[0]);
        return 0;
    }

    const char *cmd = argc > 1 ? argv[1] : "status";
    const char *psk_file = NULL;
    int zero_cmp = 0;
    int assume_yes = 0;

    for (int i = 2; i < argc; i++) {
        if (!strcmp (argv[i], "--psk-file") && i + 1 < argc) {
            psk_file = argv[++i];
        } else if (!strcmp (argv[i], "--zero")) {
            zero_cmp = 1;
        } else if (!strcmp (argv[i], CONSENT_FLAG) ||
                   !strcmp (argv[i], CONSENT_FLAG_ALT)) {
            assume_yes = 1;
        } else if (!strcmp (argv[i], "-h") || !strcmp (argv[i], "--help")) {
            usage (argv[0]);
            return 0;
        } else {
            fprintf (stderr, "Unknown or incomplete argument: %s\n",
                     argv[i]);
            usage (argv[0]);
            return 2;
        }
    }

    int do_reset = !strcmp (cmd, "reset-zero-psk") ||
                   !strcmp (cmd, "reset");
    int do_arm = !strcmp (cmd, "request-reset") ||
                 !strcmp (cmd, "arm-reset");
    int do_report = !strcmp (cmd, "status") || !strcmp (cmd, "check");
    if (!do_reset && !do_arm && !do_report) {
        fprintf (stderr, "Unknown command: %s\n", cmd);
        usage (argv[0]);
        return 2;
    }
    if (psk_file && zero_cmp) {
        fprintf (stderr, "--psk-file and --zero are mutually exclusive\n");
        return 2;
    }

    /* Arming never touches USB: it only writes the one-shot consent token
     * that the running fprintd driver consumes. */
    if (do_arm) {
        if (!confirm_break (assume_yes))
            return 2;
        return arm_reset_request ();
    }

    if (do_reset && geteuid () != 0)
        fprintf (stderr, "Note: the USB write usually requires root.\n");

    uint8_t expected[32];
    int have_expected = 0;
    const char *label = NULL;

    if (psk_file) {
        if (parse_psk_file (psk_file, expected) != 0)
            return 2;
        have_expected = 1;
        label = psk_file;
    } else if (zero_cmp) {
        memcpy (expected, ZERO_PSK_HASH, 32);
        have_expected = 1;
        label = "zero PSK";
    }

    if (libusb_init (NULL) != 0) {
        fprintf (stderr, "libusb init failed\n");
        return 3;
    }

    struct psk_dev dev;
    memset (&dev, 0, sizeof dev);
    int rc = open_device (&dev);
    if (rc != 0) {
        if (do_reset &&
            (rc == LIBUSB_ERROR_BUSY || rc == LIBUSB_ERROR_ACCESS))
            fprintf (stderr,
                     "fprintd or another process likely holds the sensor. "
                     "Stop fprintd and retry, or keep fprintd running and "
                     "use:\n  %s request-reset\n"
                     "so the driver performs the reset in place on the next "
                     "fingerprint auth.\n", argv[0]);
        libusb_exit (NULL);
        return 3;
    }

    uint8_t hash[32];
    if (read_hash (&dev, hash) != 0) {
        close_device (&dev);
        libusb_exit (NULL);
        return 4;
    }

    printf ("sensor PSK PMK hash: ");
    print_hex (hash, 32);

    int is_zero = memcmp (hash, ZERO_PSK_HASH, 32) == 0;
    int ret = 0;

    if (have_expected) {
        if (memcmp (hash, expected, 32) == 0) {
            printf ("SAME: sensor PSK hash matches %s\n", label);
        } else {
            printf ("DIFFERENT: sensor PSK hash does not match %s\n",
                    label);
            printf ("  expected: ");
            print_hex (expected, 32);
            printf ("  sensor:   ");
            print_hex (hash, 32);
            ret = 1;
        }
    } else {
        printf ("%s: %s\n",
                is_zero ? "ZERO" : "CUSTOM/UNKNOWN",
                is_zero ? "well-known all-zero PSK"
                        : "non-zero PSK (use --psk-file to identify it)");
        if (!is_zero && !do_reset) {
            printf ("\nThe libfprint driver fails closed on a PSK mismatch. "
                    "To fix:\n"
                    "  * recover the Windows PSK read-only with "
                    "recover_windows_psk.py and\n"
                    "    check with: %s check --psk-file <psk.hex>\n"
                    "  * or provision the zero PSK with: "
                    "%s reset-zero-psk\n"
                    "    (this breaks Windows Hello pairing)\n",
                    argv[0], argv[0]);
        }
    }

    if (do_reset) {
        if (is_zero) {
            printf ("Sensor already uses the all-zero PSK; "
                    "nothing to write.\n");
            ret = 0;
        } else if (!confirm_break (assume_yes)) {
            ret = 2;
        } else if (write_zero_psk (&dev) != 0) {
            fprintf (stderr, "reset failed\n");
            ret = 5;
        } else if (read_hash (&dev, hash) != 0 ||
                   memcmp (hash, ZERO_PSK_HASH, 32) != 0) {
            fprintf (stderr, "reset written but hash verification failed\n");
            ret = 5;
        } else {
            printf ("OK: sensor PSK reset to the all-zero PSK.\n");
            printf ("Restart fprintd:  sudo systemctl start fprintd\n");
            ret = 0;
        }
    }

    close_device (&dev);
    libusb_exit (NULL);
    return ret;
}
