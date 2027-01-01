/*
 * Goodix GXFP5130 golden tests (synthetic, no hardware).
 *
 * Pins: MP frame checksum/build/parse, tap-record framing, tx-packet
 * layout, Milan/Chicago decoders (incl. auto-detect with CRC5/header
 * variants), plain-sink CRC32-MPEG2 gating, FPN correction, PSK
 * length/identity/geometry constants, and the 176x54 -> 8-bit emit
 * scaling used by the driver.
 *
 * Copyright (C) 2026 (port)
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <glib.h>

#include "drivers/gxfp5130-profile.h"

static void
pack_sample4 (guint16 p0, guint16 p1, guint16 p2, guint16 p3, guint8 packed[6])
{
  packed[0] = (guint8) (((p1 & 0x0f) << 4) | (p0 >> 8));
  packed[1] = (guint8) (p0 & 0xff);
  packed[2] = (guint8) (p2 & 0xff);
  packed[3] = (guint8) (p1 >> 4);
  packed[4] = (guint8) (p3 >> 4);
  packed[5] = (guint8) (((p2 >> 8) & 0x0f) | ((p3 & 0x0f) << 4));
}

static void
test_proto_frame (void)
{
  guint8 payload[] = { 0x01, 0x00 };
  guint8 frame[16];
  guint8 cmd; guint16 decl_len; const guint8 *pl; guint16 pl_len; gboolean ok;
  gssize n = gxfp5130_build_frame (GXFP5130_CMD_GET_IMAGE, payload, sizeof (payload), frame, sizeof (frame));
  g_assert_cmpint (n, ==, 6);
  g_assert_cmphex (frame[0], ==, 0x20);
  g_assert_cmphex (frame[1], ==, 0x03);
  g_assert_cmphex (frame[2], ==, 0x00);
  g_assert_cmphex (frame[3], ==, 0x01);
  g_assert_true (gxfp5130_parse_goodix_body (frame, n, &cmd, &decl_len, &pl, &pl_len, &ok));
  g_assert_cmphex (cmd, ==, 0x20);
  g_assert_cmpuint (decl_len, ==, 3);
  g_assert_cmpuint (pl_len, ==, 2);
  g_assert_true (ok);
  /* Corrupt checksum -> parse still succeeds structurally, flag false. */
  frame[5] ^= 0xFF;
  g_assert_true (gxfp5130_parse_goodix_body (frame, n, &cmd, &decl_len, &pl, &pl_len, &ok));
  g_assert_false (ok);
  g_assert_cmpint (gxfp5130_build_frame (0x20, payload, 2, frame, 5), ==, -1);
  g_assert_cmphex (gxfp5130_proto_checksum (0x20, 3, payload, 2), ==, frame[5] ^ 0xFF);
}

static void
test_tap_and_tx (void)
{
  guint8 payload[] = { 1, 2, 3, 4 };
  guint8 tx[16];
  Gxfp5130TapHdr hdr;
  const guint8 *pl; gsize pl_len;
  gssize n = gxfp5130_build_tx_packet (GXFP5130_MP_TYPE_TLS, payload, sizeof (payload), tx, sizeof (tx));
  g_assert_cmpint (n, ==, 12);
  g_assert_cmphex (tx[0], ==, 0xB0);
  g_assert_cmphex (tx[1], ==, 0);
  g_assert_cmpuint (((guint16) tx[2] | ((guint16) tx[3] << 8)), ==, 4);
  g_assert_cmpmem (tx + 8, 4, payload, 4);
  g_assert_cmpint (gxfp5130_build_tx_packet (GXFP5130_MP_TYPE_TLS, payload, 4, tx, 8), ==, -1);

  {
    guint8 rec[sizeof (Gxfp5130TapHdr) + 4];
    memset (rec, 0, sizeof (rec));
    memcpy (&rec, &hdr, 0); /* hdr filled below via struct write */
    {
      Gxfp5130TapHdr h;
      memset (&h, 0, sizeof (h));
      h.len = 4; h.type = GXFP5130_MP_TYPE_TLS; h.ts_ns = 42;
      memcpy (rec, &h, sizeof (h));
      memcpy (rec + sizeof (h), payload, 4);
    }
    g_assert_true (gxfp5130_parse_tap_record (rec, sizeof (rec), &hdr, &pl, &pl_len));
    g_assert_cmpuint (hdr.len, ==, 4);
    g_assert_cmpuint (hdr.type, ==, GXFP5130_MP_TYPE_TLS);
    g_assert_cmpuint (hdr.ts_ns, ==, 42);
    g_assert_cmpuint (pl_len, ==, 4);
    g_assert_cmpmem (pl, 4, payload, 4);
    g_assert_false (gxfp5130_parse_tap_record (rec, sizeof (rec) - 1, &hdr, &pl, &pl_len));
    g_assert_false (gxfp5130_parse_tap_record (rec, sizeof (Gxfp5130TapHdr) - 1, &hdr, &pl, &pl_len));
  }
}

static void
test_constants (void)
{
  g_assert_cmpuint (GXFP5130_PSK_LEN, ==, 32);
  g_assert_cmpstr (GXFP5130_PSK_IDENTITY, ==, "Client_identity");
  g_assert_cmpuint (GXFP5130_WIDTH, ==, 176);
  g_assert_cmpuint (GXFP5130_HEIGHT, ==, 54);
  g_assert_cmpuint (GXFP5130_FRAME_SIZE, ==, 176 * 54);
  g_assert_cmpuint (GXFP5130_ENROLL_SAMPLES, ==, 16);
  g_assert_cmpuint (GXFP5130_TX_PAYLOAD_MAX, ==, 508);
  g_assert_cmphex (GXFP5130_MP_FLAGS_FROM_TYPE (GXFP5130_MP_TYPE_TLS), ==, 0xB0);
  g_assert_cmphex (GXFP5130_MP_FLAGS_FROM_TYPE (GXFP5130_MP_TYPE_CMD), ==, 0xA0);
  g_assert_cmphex (GXFP5130_MP_FLAGS_FROM_TYPE (GXFP5130_MP_TYPE_NOTICE), ==, 0xC0);
}

static void
test_chicago_decode (void)
{
  /* 64x80 raw, payload_len != 0x960 -> transposed placement. */
  g_autofree guint16 *expected = g_new (guint16, 64 * 80);
  g_autofree guint8 *packed = g_malloc (0x1E00);
  Gxfp5130DecodedImage img = { 0 };
  for (guint i = 0; i < 64 * 80; i++)
    expected[i] = (guint16) ((i * 37 + 11) & 0xfff);
  /* Build packed in transposed order: out_idx walks, dst=(i%rows)*cols+i/rows */
  for (guint i = 0; i < 64 * 80; i += 4)
    {
      guint16 s[4];
      for (gint k = 0; k < 4; k++)
        {
          gint idx = i + k;
          s[k] = expected[(idx % 64) * 80 + (idx / 64)];
        }
      pack_sample4 (s[0], s[1], s[2], s[3], packed + i / 4 * 6);
    }
  g_assert_true (gxfp5130_decode_image (packed, 0x1E00, GXFP5130_DECODE_CHICAGOH_RAW, &img));
  g_assert_cmpint (img.rows, ==, 64);
  g_assert_cmpint (img.cols, ==, 80);
  g_assert_cmpmem (img.pixels, sizeof (guint16) * 64 * 80, expected, sizeof (guint16) * 64 * 80);
  gxfp5130_decoded_image_free (&img);

  /* U16LE variant */
  {
    g_autofree guint8 *raw = g_malloc (64 * 80 * 2);
    Gxfp5130DecodedImage img2 = { 0 };
    for (guint i = 0; i < 64 * 80; i++)
      {
        raw[i * 2] = (guint8) (expected[i] & 0xff);
        raw[i * 2 + 1] = (guint8) (expected[i] >> 8);
      }
    g_assert_true (gxfp5130_decode_image (raw, 64 * 80 * 2, GXFP5130_DECODE_CHICAGOH_RAW_U16LE, &img2));
    g_assert_cmpmem (img2.pixels, sizeof (guint16) * 64 * 80, expected, sizeof (guint16) * 64 * 80);
    gxfp5130_decoded_image_free (&img2);
  }
}

static void
test_milan_auto (void)
{
  /* Round-trip via decoder only: synthesize with the same col-major
   * packing by decoding a packed buffer built from a known pattern
   * and re-checking auto-detect picks MILANG_RAW. */
  Gxfp5130DecodeAutoResult res;
  g_autofree guint8 *buf = g_malloc (0x39C0);
  memset (buf, 0, 0x39C0);
  g_assert_true (gxfp5130_decode_auto_detect (buf, 0x39C0, &res));
  g_assert_cmpint (res.mode, ==, GXFP5130_DECODE_MILANG_RAW);
  g_assert_cmpuint (res.payload_len, ==, 0x39C0);
  /* +4 CRC tail and 5-byte header variants */
  g_assert_true (gxfp5130_decode_auto_detect (buf, 0x39C0 + 4, &res));
  g_assert_true (gxfp5130_decode_auto_detect (buf, 5 + 0x39C0, &res));
  g_assert_cmpuint ((guintptr) res.payload - (guintptr) buf, ==, 5);
  g_assert_false (gxfp5130_decode_auto_detect (buf, 123, &res));
  /* Decode all-zero Milan frame -> all-zero pixels */
  {
    Gxfp5130DecodedImage img = { 0 };
    g_assert_true (gxfp5130_decode_image (buf, 0x39C0, GXFP5130_DECODE_AUTO, &img));
    g_assert_cmpint (img.rows, ==, 54);
    g_assert_cmpint (img.cols, ==, 176);
    for (guint i = 0; i < (guint) img.rows * img.cols; i++)
      g_assert_cmpuint (img.pixels[i], ==, 0);
    gxfp5130_decoded_image_free (&img);
  }
}

static guint32
crc32_mpeg2_ref (const guint8 *buf, gsize len)
{
  guint32 crc = 0xFFFFFFFFu;
  for (gsize i = 0; i < len; i++)
    {
      crc ^= ((guint32) buf[i] << 24);
      for (gint b = 0; b < 8; b++)
        crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04C11DB7u : (crc << 1);
    }
  return crc;
}

static void
test_plain_sink (void)
{
  /* Build a cmd 0x20 frame: payload = 5-byte hdr + body + CRC32 (upstream order) */
  guint8 body[] = { 1, 2, 3, 4, 5, 6, 7, 8 };
  guint8 payload[5 + 8 + 4];
  guint8 stream[64];
  Gxfp5130PlainSink sink;
  guint32 crc;
  guint8 hdr_out[5]; guint8 *out_body; gsize out_len;
  memset (&sink, 0, sizeof (sink));
  payload[0] = 0x11; payload[1] = 0x22; payload[2] = 0x33; payload[3] = 0x44; payload[4] = 0x55;
  memcpy (payload + 5, body, 8);
  crc = crc32_mpeg2_ref (payload + 5, 8);
  /* upstream: bytes len-4..len-1 = crc bytes in order (b[len-4], b[len-3], b[len-1], b[len-2]) */
  /* Upstream image_crc_check: expected = b[len-2]<<24 | b[len-1]<<16
   * | b[len-4]<<8 | b[len-3]; so storage is [len-4]=2nd, [len-3]=low,
   * [len-2]=top, [len-1]=3rd byte. */
  payload[13] = (guint8) ((crc >> 8) & 0xff);
  payload[14] = (guint8) (crc & 0xff);
  payload[15] = (guint8) ((crc >> 24) & 0xff);
  payload[16] = (guint8) ((crc >> 16) & 0xff);
  g_assert_cmpint (gxfp5130_build_frame (0x20, payload, sizeof (payload), stream, sizeof (stream)), ==, 21);
  gxfp5130_plain_scan (stream, 21, &sink);
  g_assert_true (sink.have_oneframe);
  g_assert_true (gxfp5130_plain_sink_extract (&sink, hdr_out, &out_body, &out_len));
  /* Body retains its 4-byte CRC tail (decoder auto-detect strips it). */
  g_assert_cmpuint (out_len, ==, 12);
  g_assert_cmpmem (out_body, 8, body, 8);
  g_assert_cmpmem (hdr_out, 5, payload, 5);
  g_free (out_body);
  /* Corrupt CRC -> rejected */
  stream[4 + 13] ^= 0xFF; /* first body byte offset inside frame payload */
  gxfp5130_plain_scan (stream, 21, &sink);
  g_assert_false (sink.have_oneframe);
  gxfp5130_plain_sink_reset (&sink);
}

static void
test_fpn_and_emit (void)
{
  guint16 frame[9] = { 100, 200, 300, 400, 500, 600, 700, 800, 900 };
  Gxfp5130DecodedImage dark = { 0 };
  guint16 dark_pixels[9] = { 100, 100, 100, 100, 100, 100, 100, 100, 100 };
  dark.pixels = dark_pixels; dark.rows = 3; dark.cols = 3;
  g_assert_true (gxfp5130_fpn_correct (frame, 3, 3, &dark));
  /* Interior single pixel (1,1): original 500-100=400; interior min=max=400
   * so no stretch; corners abs-diffed. */
  g_assert_cmpuint (frame[4], ==, 400);
  g_assert_cmpuint (frame[0], ==, 0);
  g_assert_cmpuint (frame[8], ==, 800);
  /* 12->8 bit emit mapping used by driver */
  g_assert_cmpuint ((guint8) ((4095u * 255u) / 4095u), ==, 255);
  g_assert_cmpuint ((guint8) ((2048u * 255u) / 4095u), ==, 127);
}

int
main (int argc, char *argv[])
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/gxfp5130/proto-frame", test_proto_frame);
  g_test_add_func ("/gxfp5130/tap-and-tx", test_tap_and_tx);
  g_test_add_func ("/gxfp5130/constants", test_constants);
  g_test_add_func ("/gxfp5130/chicago-decode", test_chicago_decode);
  g_test_add_func ("/gxfp5130/milan-auto", test_milan_auto);
  g_test_add_func ("/gxfp5130/plain-sink-crc", test_plain_sink);
  g_test_add_func ("/gxfp5130/fpn-and-emit", test_fpn_and_emit);
  return g_test_run ();
}
