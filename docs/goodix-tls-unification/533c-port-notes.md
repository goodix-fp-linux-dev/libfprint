# Goodix 27c6:533c port notes — shared-core mapping

## Status

Hardware-verified driver (PR #40, fork of daemonhorn), ported onto the
shared `goodix-tls-*` cores **as far as genuinely applicable**, opt-in only
(`-Ddrivers=goodix533c`), claims only `27c6:533c`. The auth/enroll/match
split, capture-test fixture, LED-free press-scan flow, and the
session-dynamic FDT baseline are preserved unchanged.

## What mapped to the shared cores

| Piece | Core used | Notes |
|---|---|---|
| Outbound command framing (0xA0) | `goodix_tls_build_command` | `send_protocol()` builds via the core, zero-padded to 64 B. The one `calc_checksum=FALSE` caller (NOP) patches the inner checksum byte to `0x88` after building, exactly as `goodix_encode_protocol` did. |
| Outbound TLS handshake framing (0xB0) | `goodix_tls_build_tls` | `send_pack()` for `GOODIX_FLAGS_TLS`. |
| Inbound container framing | `goodix_tls_validate_container` | `receive_pack()` validates header checksum + exact declared length before dispatch; incomplete packs still wait for more USB data. |
| Inbound command-reply parsing | `goodix_tls_parse_command_reply` | `handle_protocol_pack()` reassembles the 0xA0 container from the inner packet and parses it through the core; ACKs (`0xb0`) and data replies both flow through it. |
| Frame unpacking (108×88, 6-byte groups) | `goodix_tls_image_unpack_frame` + `GOODIX533C_GEOMETRY` | `decode_frame()` delegates to the core geometry descriptor (27 groups/row, 162 B/row, row-major, no header/trailer). Byte-identical nibble interleave to the original `decode_frame()`. Golden round-trip test in `tests/test-goodix533c.c`. |
| Config blob / PSK hash / geometry | `goodix533c-profile.{c,h}` | 256-byte vendor config, PSK hash, PSK flags and the geometry descriptor, following the `goodix55x4-profile` shape. |

## What stayed device-local, and why

* **TLS session (`goodixtls.c`, socketpair + pthread + blocking `SSL_accept`)** —
  not the memory-BIO `goodix-tls-session` pump. The session core's PSK
  callback is restricted to `GOODIX_TLS_SESSION_CIPHER`
  (`PSK-AES128-CBC-SHA256`) and the identity `Client_identity`. The 533c
  handshake was hardware-verified against the socketpair server, which
  negotiates `TLS1.2` with cipher list `ALL` and a zero-PSK callback
  that ignores the identity. Rewriting the verified handshake onto the
  session core would change cipher negotiation and the ClientHello
  handling in ways that cannot be re-verified without hardware. The
  533c `goodixtls.c` is therefore kept, minus its `goodix.h` dependency.
* **PSK verification** — local compare against the profile hash.
  `goodix_tls_psk_check_pmk_hash()` expects the `0xbb020007` TLV reply
  shape (status, TLV, `0x20`, zeros, hash). The 533c reply uses TLV
  `0xbb020001` and a different layout, so the handler parses the 533c
  shape directly and compares to `goodix533c_psk_hash`. No PSK is ever
  written, as in the original.
* **Config upload** — the 256-byte blob is uploaded verbatim. The
  original driver reads OTP only to complete the open sequence; it
  never patches the config, so `goodix-tls-config`'s OTP patching /
  checksum fixup is not applied (the blob's trailing checksum is
  already correct).
* **Image pipeline** — `squash_frame_linear` (min-max over all pixels)
  and `flat_field_squash` (least-squares regression of the live frame
  against the no-finger reference) are device-specific: the core's
  `normalize_u16` is a border-interior percentile stretch and
  `flat_field` is a Q13 gain/baseline model, neither of which matches
  the verified 533c math. Both stay local, unchanged.
* **Transport / SSM state machine** — the single-in-flight
  ack/reply dispatch, `await_fdt_down_push` (unsolicited finger-down
  push), the session-dynamic FDT template (24-byte threshold template
  measured fresh each `open()` and appended to every FDT arm/query),
  finger-wait / finger-up sub-SSMs, and the `FpDeviceClass`
  enroll/verify/identify split are all hardware-verified behaviour and
  stay in `goodix533c.c` / `goodix533c-{enroll,auth,match}.c`.
* **0xB2 (TLS_DATA) framing** — `send_pack()` frames 0xB2 locally with
  the same header shape as the core; the core has no 0xB2 builder.
  Inbound 0xB2 packs are delivered raw (9-byte pre-record header
  stripped in `decode_get_image_reply`), as before.
* **SIGFM matching** — `sigfm/` is vendored from the survey tree and
  built only when `goodix533c` is enabled (OpenCV dependency stays
  opt-in, as in the survey).

## Hardware-verified behaviours preserved

* `open()`: nop (timeout-tolerant) → firmware regex
  `^GF5288_GM168SEC_APP_1[0-9]{4}$` → preset-PSK read (all-zero PSK
  only) → reset → chip-id / OTP reads → TLS handshake → config upload →
  FDT baseline measurement.
* Attempt-scoped capture: reference (calibrate) frame at gain `0xc2`,
  finger-down push wait (30 s), live frame at flags `0x41`, gain
  `0xc2` (deliberate deviation from the Python driver's `0x86`, which
  clipped ~47% of pixels on this unit), flat-field against the fresh
  reference, clipped-fraction quality gate (`>= 0xfff`, >10% rejected).
* Enroll: 8 stages; verify/identify: SIGFM, `BEST_MIN 150`,
  `MIN_CAPTURE_KEYPOINTS 20`, finger-up wait before reporting results.
* `capture_test` fixture (`goodix533c-capture-test`) unchanged in
  behaviour: chains the four sub-SSMs and returns raw/squashed,
  live-raw, and flat-fielded frames.

## Tests

`tests/test-goodix533c.c` (unit-tests suite): geometry descriptor,
unpack round-trip via a pack helper, wrong-length rejection, config
first/last bytes, PSK hash/flags, and the command-builder golden
vector. No umockdev fixture: the survey's pcap fixture cannot pass
the TLS handshake (fresh `SSL_accept` randomness every run), so the
533c is verified by hardware and by these golden tests only.
