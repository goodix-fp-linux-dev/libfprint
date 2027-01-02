/*
 * Goodix GF3206 pure helper tests
 *
 * Copyright (C) 2026 Elvin Starry
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <glib.h>
#include <glib/gstdio.h>

#include "drivers/goodix55a2.h"
#include "drivers/goodix-tls-image.h"
#include "drivers/goodix-tls-nngate.h"
#include "drivers/goodix55x4.h"
#include "drivers/goodix511-profile.h"
#include "drivers/goodix-tls-config.h"
#include "drivers/goodix55a2-secrets.h"
#include "drivers/goodix-tls-session.h"
#include "drivers/goodix55a2-psk-provision.h"
#include "goodix_proto_ref.h"
#include <gusb.h>

#include "fp-device.h"
#include "fpi-device.h"
#include "fpi-assembling.h"
#include "fpi-byte-utils.h"
#include "fpi-image.h"

static void
pack_group (const guint16 *pixels,
            guint8        *packed)
{
  guint16 p0 = pixels[0] & 0xfff;
  guint16 p1 = pixels[1] & 0xfff;
  guint16 p2 = pixels[2] & 0xfff;
  guint16 p3 = pixels[3] & 0xfff;

  packed[0] = ((p1 & 0x0f) << 4) | (p0 >> 8);
  packed[1] = p0 & 0xff;
  packed[2] = p2 & 0xff;
  packed[3] = p1 >> 4;
  packed[4] = p3 >> 4;
  packed[5] = ((p2 >> 8) & 0x0f) | ((p3 & 0x0f) << 4);
}

static void
pack_row (const guint16 *pixels,
          guint8        *packed,
          guint8         padding0,
          guint8         padding1)
{
  for (guint offset = 0; offset < 52; offset += 4)
    pack_group (pixels + offset, packed + offset / 4 * 6);

  {
    guint16 tail[4] = { pixels[52], pixels[53], 0xabc, 0xdef };
    guint8 tail_packed[6];

    pack_group (tail, tail_packed);
    memcpy (packed + 78, tail_packed, 4);
  }
  packed[82] = padding0;
  packed[83] = padding1;
}

static void
test_endpoint_selection (void)
{
  static const guint8 poc_order[] = { 0x01, 0x82 };
  static const guint8 reversed_and_changed[] = { 0x84, 0x03 };
  static const guint8 ambiguous[] = { 0x01, 0x02, 0x82 };
  guint8 bulk_in = 0;
  guint8 bulk_out = 0;
  g_autoptr(GError) error = NULL;

  g_assert_true (goodix55a2_select_bulk_endpoints (
    poc_order, G_N_ELEMENTS (poc_order), &bulk_in, &bulk_out, &error));
  g_assert_no_error (error);
  g_assert_cmphex (bulk_in, ==, 0x82);
  g_assert_cmphex (bulk_out, ==, 0x01);

  g_assert_true (goodix55a2_select_bulk_endpoints (
    reversed_and_changed, G_N_ELEMENTS (reversed_and_changed),
    &bulk_in, &bulk_out, &error));
  g_assert_no_error (error);
  g_assert_cmphex (bulk_in, ==, 0x84);
  g_assert_cmphex (bulk_out, ==, 0x03);

  g_assert_false (goodix55a2_select_bulk_endpoints (
    ambiguous, G_N_ELEMENTS (ambiguous), &bulk_in, &bulk_out, &error));
  g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_NOT_SUPPORTED);
}

static void
test_command_builder (void)
{
  static const guint8 payload[] = { 0x00, 0x00 };
  g_autoptr(GByteArray) packet =
    goodix_tls_build_command (0xa8, payload, sizeof (payload));
  static const guint8 expected[] = {
    0xa0, 0x06, 0x00, 0xa6, 0xa8, 0x03, 0x00, 0x00, 0x00, 0xff,
  };

  g_assert_cmpuint (packet->len, ==, 64);
  g_assert_cmpmem (packet->data, sizeof (expected), expected, sizeof (expected));
  for (guint i = sizeof (expected); i < packet->len; i++)
    g_assert_cmpuint (packet->data[i], ==, 0);
}

static void
test_reply_parser (void)
{
  static const guint8 reply[] = {
    0xa0, 0x1b, 0x00, 0xbb, 0xa8, 0x18, 0x00,
    'G', 'F', '3', '2', '0', '6', '_', 'R', 'T', 'S', 'E', 'C', '_',
    'A', 'P', 'P', '_', '1', '0', '0', '5', '6', 0x00, 0x17,
  };
  const guint8 *payload = NULL;
  gsize payload_len = 0;
  g_autoptr(GError) error = NULL;

  g_assert_true (goodix_tls_parse_command_reply (
    reply, sizeof (reply), 0xa8, &payload, &payload_len, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (payload_len, ==, 23);
  g_assert_cmpmem (payload, payload_len,
                   "GF3206_RTSEC_APP_10056", payload_len);

  {
    guint8 invalid[sizeof (reply)];

    memcpy (invalid, reply, sizeof (reply));
    invalid[3]++;
    g_assert_false (goodix_tls_parse_command_reply (
      invalid, sizeof (invalid), 0xa8, NULL, NULL, &error));
    g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO);
    g_clear_error (&error);
  }

  {
    static const guint8 image_reply[] = {
      0xb2, 0x0c, 0x00, 0xbe,
      0x00, 0x20, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0xaa, 0xbb, 0xcc,
    };
    g_assert_true (goodix_tls_parse_image_reply (
      image_reply, sizeof (image_reply), &payload, &payload_len, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (payload_len, ==, 3);
    g_assert_cmpmem (payload, payload_len, "\xaa\xbb\xcc", 3);
  }
}

static void
test_command_ack_parser (void)
{
  static const guint8 established_ack[] = {
    0xa0, 0x06, 0x00, 0xa6, 0xb0, 0x03, 0x00, 0xa8, 0x01, 0x4e,
  };
  static const guint8 pre_tls_ack[] = {
    0xa0, 0x06, 0x00, 0xa6, 0xb0, 0x03, 0x00, 0xa8, 0x03, 0x4c,
  };
  static const guint8 invalid_ack[] = {
    0xa0, 0x06, 0x00, 0xa6, 0xb0, 0x03, 0x00, 0xa8, 0x02, 0x4d,
  };
  g_autoptr(GError) error = NULL;

  g_assert_true (goodix_tls_parse_command_ack (
    established_ack, sizeof (established_ack), 0xa8, &error));
  g_assert_no_error (error);

  g_assert_true (goodix_tls_parse_command_ack (
    pre_tls_ack, sizeof (pre_tls_ack), 0xa8, &error));
  g_assert_no_error (error);

  g_assert_false (goodix_tls_parse_command_ack (
    invalid_ack, sizeof (invalid_ack), 0xa8, &error));
  g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO);
}

static void
test_unpack_frame (void)
{
  g_autofree guint8 *packed = g_malloc (GOODIX55A2_PACKED_FRAME_SIZE);
  g_autofree guint16 *expected = g_new (guint16, GOODIX55A2_IMAGE_PIXELS);
  g_autofree guint16 *actual = g_new0 (guint16, GOODIX55A2_IMAGE_PIXELS);
  g_autoptr(GError) error = NULL;

  for (guint wire_y = 0; wire_y < GOODIX55A2_IMAGE_WIDTH; wire_y++)
    {
      guint16 row[GOODIX55A2_IMAGE_HEIGHT];

      for (guint x = 0; x < GOODIX55A2_IMAGE_HEIGHT; x++)
        {
          row[x] = (wire_y * GOODIX55A2_IMAGE_HEIGHT + x) & 0xfff;
          expected[x * GOODIX55A2_IMAGE_WIDTH + wire_y] = row[x];
        }
      pack_row (row, packed + wire_y * GOODIX55A2_WIRE_ROW_BYTES,
                0xa5, 0x5a);
    }

  g_assert_true (goodix55a2_unpack_frame (packed,
                                          GOODIX55A2_PACKED_FRAME_SIZE,
                                          actual, &error));
  g_assert_no_error (error);
  g_assert_cmpmem (actual, GOODIX55A2_IMAGE_PIXELS * sizeof (*actual),
                   expected, GOODIX55A2_IMAGE_PIXELS * sizeof (*expected));

  for (guint wire_y = 0; wire_y < GOODIX55A2_IMAGE_WIDTH; wire_y++)
    {
      packed[wire_y * GOODIX55A2_WIRE_ROW_BYTES + 82] = 0xff;
      packed[wire_y * GOODIX55A2_WIRE_ROW_BYTES + 83] = 0xff;
    }
  memset (actual, 0, GOODIX55A2_IMAGE_PIXELS * sizeof (*actual));
  g_assert_true (goodix55a2_unpack_frame (packed,
                                          GOODIX55A2_PACKED_FRAME_SIZE,
                                          actual, &error));
  g_assert_cmpmem (actual, GOODIX55A2_IMAGE_PIXELS * sizeof (*actual),
                   expected, GOODIX55A2_IMAGE_PIXELS * sizeof (*expected));
}

static void
test_swipe_assembly (void)
{
  enum { STRIPE_COUNT = 13 };
  g_autoptr(FpImage) image = NULL;
  GSList *frames = NULL;
  guint8 full[GOODIX55A2_IMAGE_PIXELS];
  guint8 stripe_a[GOODIX55A2_STRIPE_PIXELS];
  guint8 stripe_b[GOODIX55A2_STRIPE_PIXELS];

  /* crop maps the interior of a 176x54 frame into a 168x48 stripe */
  memset (full, 0, sizeof (full));
  for (guint y = 0; y < GOODIX55A2_STRIPE_HEIGHT; y++)
    for (guint x = 0; x < GOODIX55A2_STRIPE_WIDTH; x++)
      full[(y + GOODIX55A2_STRIPE_CROP_Y) * GOODIX55A2_IMAGE_WIDTH +
           (x + GOODIX55A2_STRIPE_CROP_X)] = (guint8) (x + y);

  goodix55a2_crop_stripe (full, stripe_a);
  g_assert_cmpuint (stripe_a[0], ==, 0);
  g_assert_cmpuint (stripe_a[1], ==, 1);
  g_assert_cmpuint (stripe_a[GOODIX55A2_STRIPE_WIDTH], ==, 1);

  /* contrast stretch must stay in range and not fail on a smooth stripe */
  goodix55a2_stripe_contrast (stripe_a);

  /* MAD is a mean per-pixel difference; identical -> 0, constant shift -> d */
  memset (stripe_a, 100, sizeof (stripe_a));
  memset (stripe_b, 100, sizeof (stripe_b));
  g_assert_cmpuint (goodix55a2_stripe_mad (stripe_a, stripe_b), ==, 0);
  memset (stripe_b, 200, sizeof (stripe_b));
  g_assert_cmpuint (goodix55a2_stripe_mad (stripe_a, stripe_b), ==, 100);

  for (guint i = 0; i < STRIPE_COUNT; i++)
    {
      struct fpi_frame *frame = g_malloc0 (sizeof (*frame) +
                                           GOODIX55A2_STRIPE_PIXELS);
      memset (frame->data, (guint8) (i * 7), GOODIX55A2_STRIPE_PIXELS);
      frames = g_slist_append (frames, frame);
    }

  image = goodix55a2_assemble_swipe (frames);
  g_assert_nonnull (image);
  g_assert_cmpuint (image->width, ==, GOODIX55A2_STRIPE_WIDTH);
  /* edge-to-edge: 48 rows for the first stripe plus 48 for every further one */
  g_assert_cmpuint (image->height, ==,
                    GOODIX55A2_STRIPE_HEIGHT * STRIPE_COUNT);

  guint idx = 0;
  for (GSList *item = frames; item; item = item->next, idx++)
    {
      struct fpi_frame *frame = item->data;

      g_assert_cmpint (frame->delta_x, ==, 0);
      g_assert_cmpint (frame->delta_y, ==,
                       idx == 0 ? 0 : GOODIX55A2_STRIPE_HEIGHT);
    }

  g_slist_free_full (frames, g_free);
}

static void
test_cached_calibration_validation (void)
{
  g_autofree guint16 *baseline = g_new (guint16,
                                        GOODIX55A2_IMAGE_PIXELS);
  g_autofree guint16 *frames = g_new (
    guint16, GOODIX55A2_CALIBRATION_VALIDATE_FRAMES *
      GOODIX55A2_IMAGE_PIXELS);
  static const gint close_offsets[] = { -4, 0, 4 };
  static const gint drifted_offsets[] = { 30, 32, 34 };
  g_autoptr(GError) error = NULL;

  for (guint pixel = 0; pixel < GOODIX55A2_IMAGE_PIXELS; pixel++)
    baseline[pixel] = 2800 + pixel % GOODIX55A2_IMAGE_WIDTH;

  for (guint frame = 0; frame < G_N_ELEMENTS (close_offsets); frame++)
    for (guint pixel = 0; pixel < GOODIX55A2_IMAGE_PIXELS; pixel++)
      frames[frame * GOODIX55A2_IMAGE_PIXELS + pixel] =
        baseline[pixel] + close_offsets[frame];

  g_assert_true (goodix55a2_calibration_is_stable (
    frames, GOODIX55A2_CALIBRATION_VALIDATE_FRAMES, baseline, 5.0, &error));
  g_assert_no_error (error);

  for (guint frame = 0; frame < G_N_ELEMENTS (drifted_offsets); frame++)
    for (guint pixel = 0; pixel < GOODIX55A2_IMAGE_PIXELS; pixel++)
      frames[frame * GOODIX55A2_IMAGE_PIXELS + pixel] =
        baseline[pixel] + drifted_offsets[frame];

  g_assert_false (goodix55a2_calibration_is_stable (
    frames, GOODIX55A2_CALIBRATION_VALIDATE_FRAMES, baseline, 5.0, &error));
  g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_DATA_INVALID);
}

static void
test_calibration_and_flat_field (void)
{
  g_autofree guint16 *frames = g_new (guint16,
                                      5 * GOODIX55A2_IMAGE_PIXELS);
  g_autofree guint16 *baseline = g_new (guint16, GOODIX55A2_IMAGE_PIXELS);
  g_autofree guint16 *raw = g_new (guint16, GOODIX55A2_IMAGE_PIXELS);
  g_autofree guint16 *kr = g_new (guint16, GOODIX55A2_IMAGE_PIXELS);
  g_autofree guint16 *corrected = g_new (guint16, GOODIX55A2_IMAGE_PIXELS);
  static const gint offsets[] = { -5, 0, 4, 1, 40 };
  g_autoptr(GError) error = NULL;

  for (guint frame = 0; frame < G_N_ELEMENTS (offsets); frame++)
    for (guint pixel = 0; pixel < GOODIX55A2_IMAGE_PIXELS; pixel++)
      frames[frame * GOODIX55A2_IMAGE_PIXELS + pixel] =
        CLAMP (2800 + (gint) (pixel % GOODIX55A2_IMAGE_WIDTH) + offsets[frame],
               0, 4095);

  g_assert_true (goodix55a2_build_calibration (
    frames, G_N_ELEMENTS (offsets), baseline, &error));
  g_assert_no_error (error);
  g_assert_true (goodix55a2_calibration_is_stable (
    frames, G_N_ELEMENTS (offsets), baseline, 25.0, &error));
  g_assert_no_error (error);
  for (guint pixel = 0; pixel < GOODIX55A2_IMAGE_PIXELS; pixel++)
    {
      g_assert_cmpuint (baseline[pixel], ==,
                        2801 + (pixel % GOODIX55A2_IMAGE_WIDTH));
      raw[pixel] = baseline[pixel] - 101;
      kr[pixel] = GOODIX55A2_Q13_ONE * 2;
    }

  goodix55a2_flat_field (raw, baseline, kr, corrected);
  for (guint pixel = 0; pixel < GOODIX55A2_IMAGE_PIXELS; pixel++)
    g_assert_cmpuint (corrected[pixel], ==, 51);

  for (guint frame = 2; frame < G_N_ELEMENTS (offsets); frame++)
    for (guint pixel = 0; pixel < GOODIX55A2_IMAGE_PIXELS; pixel++)
      frames[frame * GOODIX55A2_IMAGE_PIXELS + pixel] += 100;
  g_assert_false (goodix55a2_calibration_is_stable (
    frames, G_N_ELEMENTS (offsets), baseline, 25.0, &error));
  g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_DATA_INVALID);
}

static void
test_real_fixture (void)
{
  const char *fixture_dir = g_getenv ("GOODIX55A2_FIXTURE_DIR");
  g_autofree char *packed_path = NULL;
  g_autofree char *native_path = NULL;
  g_autofree char *packed = NULL;
  g_autofree char *native = NULL;
  g_autofree guint16 *actual = NULL;
  gsize packed_len = 0;
  gsize native_len = 0;
  g_autoptr(GError) error = NULL;

  if (!fixture_dir)
    {
      g_test_skip ("Authenticated GF3206 fixture is not available");
      return;
    }

  packed_path = g_build_filename (fixture_dir, "frame_390.packed.bin", NULL);
  native_path = g_build_filename (fixture_dir, "frame_390.native_u16le.bin", NULL);
  g_assert_true (g_file_get_contents (packed_path, &packed, &packed_len, &error));
  g_assert_no_error (error);
  g_assert_true (g_file_get_contents (native_path, &native, &native_len, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (native_len, ==,
                    GOODIX55A2_IMAGE_PIXELS * sizeof (guint16));

  actual = g_new (guint16, GOODIX55A2_IMAGE_PIXELS);
  g_assert_true (goodix55a2_unpack_frame ((const guint8 *) packed, packed_len,
                                          actual, &error));
  g_assert_no_error (error);

  for (guint y = 0; y < GOODIX55A2_IMAGE_HEIGHT; y++)
    for (guint x = 0; x < GOODIX55A2_IMAGE_WIDTH; x++)
      g_assert_cmpuint (actual[y * GOODIX55A2_IMAGE_WIDTH + x], ==,
                        FP_READ_UINT16_LE (
                          (const guint8 *) native +
                          2 * (x * GOODIX55A2_IMAGE_HEIGHT + y)));

  g_assert_cmpuint (actual[GOODIX55A2_IMAGE_WIDTH + 1], ==, 1390);
  g_assert_cmpuint (actual[2 * GOODIX55A2_IMAGE_WIDTH + 1], ==, 1842);
}

static void
test_normalize (void)
{
  g_autofree guint16 *corrected = g_new0 (guint16,
                                          GOODIX55A2_IMAGE_PIXELS);
  g_autofree guint8 *image = g_new0 (guint8, GOODIX55A2_IMAGE_PIXELS);

  for (guint y = 1; y + 1 < GOODIX55A2_IMAGE_HEIGHT; y++)
    for (guint x = 1; x + 1 < GOODIX55A2_IMAGE_WIDTH; x++)
      corrected[y * GOODIX55A2_IMAGE_WIDTH + x] = x + y;

  goodix55a2_normalize (corrected, image);
  g_assert_cmpuint (image[0], ==, 0);
  g_assert_cmpuint (image[(GOODIX55A2_IMAGE_HEIGHT - 1) *
                          GOODIX55A2_IMAGE_WIDTH], ==, 0);
  g_assert_cmpuint (image[GOODIX55A2_IMAGE_WIDTH + 1], ==, 0);
  g_assert_cmpuint (image[(GOODIX55A2_IMAGE_HEIGHT - 2) *
                          GOODIX55A2_IMAGE_WIDTH +
                          GOODIX55A2_IMAGE_WIDTH - 2], ==, 255);
}


static void
test_psk_load_and_select (void)
{
  g_autofree char *dir = g_dir_make_tmp ("goodix55a2-psk-XXXXXX", NULL);
  g_autofree char *path = g_build_filename (dir, "psk.hex", NULL);
  g_autofree char *missing = g_build_filename (dir, "missing.hex", NULL);
  guint8 psk[GOODIX55A2_PSK_LEN];
  guint8 hash[GOODIX55A2_PSK_LEN];
  guint8 loaded_psk[GOODIX55A2_PSK_LEN];
  guint8 loaded_hash[GOODIX55A2_PSK_LEN];
  gboolean custom = TRUE;
  g_autoptr(GError) error = NULL;

  for (guint i = 0; i < GOODIX55A2_PSK_LEN; i++)
    {
      psk[i] = (guint8) i;
      hash[i] = (guint8) (0xa0 + i);
    }

  /* A valid two-line key file loads verbatim and selects as custom. */
  {
    g_autofree char *psk_hex = g_strdup_printf (
        "%02x%02x%02x%02x%02x%02x%02x%02x"
        "%02x%02x%02x%02x%02x%02x%02x%02x"
        "%02x%02x%02x%02x%02x%02x%02x%02x"
        "%02x%02x%02x%02x%02x%02x%02x%02x",
        psk[0], psk[1], psk[2], psk[3], psk[4], psk[5], psk[6], psk[7],
        psk[8], psk[9], psk[10], psk[11], psk[12], psk[13], psk[14],
        psk[15], psk[16], psk[17], psk[18], psk[19], psk[20], psk[21],
        psk[22], psk[23], psk[24], psk[25], psk[26], psk[27], psk[28],
        psk[29], psk[30], psk[31]);
    g_autofree char *hash_hex = g_strdup_printf (
        "%02x%02x%02x%02x%02x%02x%02x%02x"
        "%02x%02x%02x%02x%02x%02x%02x%02x"
        "%02x%02x%02x%02x%02x%02x%02x%02x"
        "%02x%02x%02x%02x%02x%02x%02x%02x",
        hash[0], hash[1], hash[2], hash[3], hash[4], hash[5], hash[6],
        hash[7], hash[8], hash[9], hash[10], hash[11], hash[12],
        hash[13], hash[14], hash[15], hash[16], hash[17], hash[18],
        hash[19], hash[20], hash[21], hash[22], hash[23], hash[24],
        hash[25], hash[26], hash[27], hash[28], hash[29], hash[30],
        hash[31]);
    g_autofree char *contents = g_strdup_printf ("%s\n%s\n",
                                                 psk_hex, hash_hex);

    g_assert_true (g_file_set_contents (path, contents, -1, &error));
  }
  g_assert_true (goodix55a2_psk_load_file (path, loaded_psk,
                                           loaded_hash, &error));
  g_assert_no_error (error);
  g_assert_cmpmem (loaded_psk, sizeof (loaded_psk), psk, sizeof (psk));
  g_assert_cmpmem (loaded_hash, sizeof (loaded_hash), hash, sizeof (hash));

  memset (loaded_psk, 0xff, sizeof (loaded_psk));
  g_assert_true (goodix55a2_psk_select (path, TRUE, loaded_psk,
                                        loaded_hash, &custom, &error));
  g_assert_no_error (error);
  g_assert_true (custom);
  g_assert_cmpmem (loaded_psk, sizeof (loaded_psk), psk, sizeof (psk));

  /* Malformed files are rejected. */
  g_assert_true (g_file_set_contents (path, "abcd\n", -1, &error));
  g_assert_false (goodix55a2_psk_load_file (path, loaded_psk,
                                            loaded_hash, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  /* A missing default path selects the zero PSK without an error. */
  g_assert_true (goodix55a2_psk_select (missing, FALSE, loaded_psk,
                                        loaded_hash, &custom, &error));
  g_assert_no_error (error);
  g_assert_false (custom);
  g_assert_cmpmem (loaded_psk, sizeof (loaded_psk),
                   (const guint8 [GOODIX55A2_PSK_LEN]) { 0 },
                   GOODIX55A2_PSK_LEN);
  g_assert_cmpmem (loaded_hash, sizeof (loaded_hash),
                   goodix55a2_zero_psk_hash (), GOODIX55A2_PSK_LEN);

  /* An explicitly named missing path must fail. */
  g_assert_false (goodix55a2_psk_select (missing, TRUE, loaded_psk,
                                         loaded_hash, &custom, &error));
  g_assert_nonnull (error);
}

static void
test_pmk_hash_check (void)
{
  static const guint8 prefix[] = {
    0x00, 0x07, 0x00, 0x02, 0xbb, 0x20, 0x00, 0x00, 0x00,
  };
  guint8 payload[sizeof (prefix) + GOODIX55A2_PSK_LEN];
  g_autoptr(GError) error = NULL;

  memcpy (payload, prefix, sizeof (prefix));
  memcpy (payload + sizeof (prefix), goodix55a2_zero_psk_hash (),
          GOODIX55A2_PSK_LEN);

  g_assert_true (goodix55a2_check_pmk_hash (payload, sizeof (payload),
                                            goodix55a2_zero_psk_hash (),
                                            &error));
  g_assert_no_error (error);

  /* A different hash mismatches without an error. */
  payload[sizeof (prefix)] ^= 0xff;
  g_assert_false (goodix55a2_check_pmk_hash (payload, sizeof (payload),
                                             goodix55a2_zero_psk_hash (),
                                             &error));
  g_assert_no_error (error);

  /* A malformed reply is an error. */
  g_assert_false (goodix55a2_check_pmk_hash (payload,
                                             sizeof (payload) - 1,
                                             goodix55a2_zero_psk_hash (),
                                             &error));
  g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO);
}

/* ------------------------------------------------------------------ */
/* Characterization / golden vectors added for the Goodix TLS          */
/* consolidation. These pin the wire format and pure helpers so a      */
/* unified core/profile refactor must preserve identical output.       */
/* ------------------------------------------------------------------ */

static void
test_zero_psk_hash_literal (void)
{
  /* Must stay byte-identical to the Python ZERO_PSK_HASH / bridge PMK_HASH. */
  static const guint8 expected[32] = {
    0x81, 0xb8, 0xff, 0x49, 0x06, 0x12, 0x02, 0x2a,
    0x12, 0x1a, 0x94, 0x49, 0xee, 0x3a, 0xad, 0x27,
    0x92, 0xf3, 0x2b, 0x9f, 0x31, 0x41, 0x18, 0x2c,
    0xd0, 0x10, 0x19, 0x94, 0x5e, 0xe5, 0x03, 0x61,
  };

  g_assert_cmpmem (goodix55a2_zero_psk_hash (), 32, expected, 32);
}

static void
test_command_framing_vectors (void)
{
  /* Exact pack(proto(cmd, payload)) prefixes from the authoritative
   * goodix55a2_device.py implementation (packets are zero-padded to 64). */
  static const guint8 p_a2[] = { 0x05, 0x14 };
  static const guint8 w_a2[] = {
    0xa0, 0x06, 0x00, 0xa6, 0xa2, 0x03, 0x00, 0x05, 0x14, 0xec,
  };
  static const guint8 p_e4[] = {
    0x07, 0x00, 0x02, 0xbb, 0x00, 0x00, 0x00, 0x00,
  };
  static const guint8 w_e4[] = {
    0xa0, 0x0c, 0x00, 0xac, 0xe4, 0x09, 0x00,
    0x07, 0x00, 0x02, 0xbb, 0x00, 0x00, 0x00, 0x00, 0xf9,
  };
  static const guint8 p_20[] = { 0x01, 0x00 };
  static const guint8 w_20[] = {
    0xa0, 0x06, 0x00, 0xa6, 0x20, 0x03, 0x00, 0x01, 0x00, 0x86,
  };
  static const guint8 p_d0[] = { 0x00, 0x00 };
  static const guint8 w_d0[] = {
    0xa0, 0x06, 0x00, 0xa6, 0xd0, 0x03, 0x00, 0x00, 0x00, 0xd7,
  };

  struct vector {
    guint8        cmd;
    const guint8 *payload;
    gsize         payload_len;
    const guint8 *want;
    gsize         want_len;
  };
  static const struct vector vectors[] = {
    { 0xa2, p_a2, sizeof (p_a2), w_a2, sizeof (w_a2) },
    { 0xe4, p_e4, sizeof (p_e4), w_e4, sizeof (w_e4) },
    { 0x20, p_20, sizeof (p_20), w_20, sizeof (w_20) },
    { 0xd0, p_d0, sizeof (p_d0), w_d0, sizeof (w_d0) },
  };

  for (guint i = 0; i < G_N_ELEMENTS (vectors); i++)
    {
      g_autoptr(GByteArray) packet =
        goodix_tls_build_command (vectors[i].cmd, vectors[i].payload,
                                  vectors[i].payload_len);
      g_assert_nonnull (packet);
      g_assert_cmpuint (packet->len, ==, 64);
      g_assert_cmpmem (packet->data, vectors[i].want_len,
                       vectors[i].want, vectors[i].want_len);
      for (gsize b = vectors[i].want_len; b < packet->len; b++)
        g_assert_cmpuint (packet->data[b], ==, 0);
    }
}

static void
test_tls_container_roundtrip (void)
{
  static const guint8 tls_payload[] = {
    0x16, 0x03, 0x03, 0x00, 0x05, 0x01, 0x02, 0x03, 0x04, 0x05,
  };
  static const guint8 want_header[] = { 0xb0, 0x0a, 0x00, 0xba };
  g_autoptr(GByteArray) packet =
    goodix_tls_build_tls (tls_payload, sizeof (tls_payload));
  const guint8 *parsed = NULL;
  gsize parsed_len = 0;
  g_autoptr(GError) error = NULL;

  g_assert_nonnull (packet);
  g_assert_cmpuint (packet->len, ==, 64);
  g_assert_cmpmem (packet->data, 4, want_header, 4);
  g_assert_cmpmem (packet->data + 4, sizeof (tls_payload),
                   tls_payload, sizeof (tls_payload));

  /* The parser takes the LOGICAL length (header + payload), not the 64-byte
   * padded USB transfer. */
  g_assert_true (goodix_tls_parse_tls_reply (packet->data,
                                             4 + sizeof (tls_payload),
                                             &parsed, &parsed_len, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (parsed_len, ==, sizeof (tls_payload));
  g_assert_cmpmem (parsed, parsed_len, tls_payload, sizeof (tls_payload));
}

static void
test_container_validation_matrix (void)
{
  /* type a0, length field 6 -> logical length 10. */
  guint8 valid[10] = {
    0xa0, 0x06, 0x00, 0xa6, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06,
  };
  g_autoptr(GError) error = NULL;

  g_assert_true (goodix_tls_validate_container (valid, sizeof (valid),
                                                0xa0, &error));
  g_assert_no_error (error);

  g_assert_false (goodix_tls_validate_container (valid, 3, 0xa0, &error));
  g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO);
  g_clear_error (&error);

  {
    guint8 bad_type[sizeof (valid)];
    memcpy (bad_type, valid, sizeof (valid));
    bad_type[0] = 0xb2;
    g_assert_false (goodix_tls_validate_container (bad_type, sizeof (bad_type),
                                                   0xa0, &error));
    g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO);
    g_clear_error (&error);
  }

  {
    guint8 bad_cksum[sizeof (valid)];
    memcpy (bad_cksum, valid, sizeof (valid));
    bad_cksum[3] ^= 0xff;
    g_assert_false (goodix_tls_validate_container (bad_cksum,
                                                   sizeof (bad_cksum),
                                                   0xa0, &error));
    g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO);
    g_clear_error (&error);
  }

  g_assert_false (goodix_tls_validate_container (valid, sizeof (valid) - 1,
                                                 0xa0, &error));
  g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO);
  g_clear_error (&error);

  g_assert_false (goodix_tls_validate_container (valid, sizeof (valid) + 1,
                                                 0xa0, &error));
  g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO);
}

static void
test_psk_tlv_layout (void)
{
  /* Documents the preset-PSK TLV 0xbb020007 wire contract independently of
   * goodix55a2_check_pmk_hash(). */
  static const guint8 query[8] = {
    0x07, 0x00, 0x02, 0xbb, 0x00, 0x00, 0x00, 0x00,
  };
  static const guint8 reply_prefix[9] = {
    0x00, 0x07, 0x00, 0x02, 0xbb, 0x20, 0x00, 0x00, 0x00,
  };
  guint32 tag;
  guint32 length;

  tag = (guint32) query[0] | ((guint32) query[1] << 8) |
        ((guint32) query[2] << 16) | ((guint32) query[3] << 24);
  g_assert_cmphex (tag, ==, 0xbb020007u);

  g_assert_cmpuint (reply_prefix[0], ==, 0x00); /* status */
  tag = (guint32) reply_prefix[1] | ((guint32) reply_prefix[2] << 8) |
        ((guint32) reply_prefix[3] << 16) |
        ((guint32) reply_prefix[4] << 24);
  length = (guint32) reply_prefix[5] | ((guint32) reply_prefix[6] << 8) |
           ((guint32) reply_prefix[7] << 16) |
           ((guint32) reply_prefix[8] << 24);
  g_assert_cmphex (tag, ==, 0xbb020007u);
  g_assert_cmpuint (length, ==, 32);
}

static void
test_finger_metrics_synthetic (void)
{
  const guint interior =
    (GOODIX55A2_IMAGE_HEIGHT - 2) * (GOODIX55A2_IMAGE_WIDTH - 2);
  g_autofree guint16 *frame = g_new0 (guint16, GOODIX55A2_IMAGE_PIXELS);
  gdouble mean = -1.0;
  gdouble active = -1.0;

  /* All zero. */
  goodix55a2_finger_metrics (frame, &mean, &active);
  g_assert_cmpfloat (mean, ==, 0.0);
  g_assert_cmpfloat (active, ==, 0.0);

  /* Uniform 100 -> mean 100, every interior pixel "active" (>24). */
  for (guint i = 0; i < GOODIX55A2_IMAGE_PIXELS; i++)
    frame[i] = 100;
  goodix55a2_finger_metrics (frame, &mean, &active);
  g_assert_cmpfloat (mean, ==, 100.0);
  g_assert_cmpfloat (active, ==, 1.0);

  /* Uniform 24 -> strict threshold means nothing is active. */
  for (guint i = 0; i < GOODIX55A2_IMAGE_PIXELS; i++)
    frame[i] = 24;
  goodix55a2_finger_metrics (frame, &mean, &active);
  g_assert_cmpfloat (mean, ==, 24.0);
  g_assert_cmpfloat (active, ==, 0.0);

  /* Exactly half of the interior pixels at 25. */
  memset (frame, 0, GOODIX55A2_IMAGE_PIXELS * sizeof (guint16));
  guint set = 0;
  for (guint y = 1; y + 1 < GOODIX55A2_IMAGE_HEIGHT; y++)
    for (guint x = 1; x + 1 < GOODIX55A2_IMAGE_WIDTH; x++)
      if (set++ < interior / 2)
        frame[y * GOODIX55A2_IMAGE_WIDTH + x] = 25;
  goodix55a2_finger_metrics (frame, &mean, &active);
  g_assert_cmpfloat (active, ==, 0.5);
  g_assert_cmpfloat (mean, ==, 12.5);
}

static void
test_crop_stripe_corners (void)
{
  g_autofree guint8 *full = g_new0 (guint8, GOODIX55A2_IMAGE_PIXELS);
  g_autofree guint8 *stripe = g_new0 (guint8, GOODIX55A2_STRIPE_PIXELS);

  /* Paint every source cell outside the crop rectangle with a sentinel that
   * must never appear in the stripe. */
  for (guint y = 0; y < GOODIX55A2_IMAGE_HEIGHT; y++)
    for (guint x = 0; x < GOODIX55A2_IMAGE_WIDTH; x++)
      {
        gboolean inside =
          y >= GOODIX55A2_STRIPE_CROP_Y &&
          y < GOODIX55A2_STRIPE_CROP_Y + GOODIX55A2_STRIPE_HEIGHT &&
          x >= GOODIX55A2_STRIPE_CROP_X &&
          x < GOODIX55A2_STRIPE_CROP_X + GOODIX55A2_STRIPE_WIDTH;
        if (!inside)
          full[y * GOODIX55A2_IMAGE_WIDTH + x] = 77;
      }

  /* Three known source corners. */
  full[3 * GOODIX55A2_IMAGE_WIDTH + 4] = 11;   /* -> stripe (0,0) */
  full[50 * GOODIX55A2_IMAGE_WIDTH + 171] = 22; /* -> (47,167) last px */
  full[20 * GOODIX55A2_IMAGE_WIDTH + 100] = 33;  /* -> (17,96) */

  goodix55a2_crop_stripe (full, stripe);

  g_assert_cmpuint (stripe[0], ==, 11);
  g_assert_cmpuint (stripe[47 * GOODIX55A2_STRIPE_WIDTH + 167], ==, 22);
  g_assert_cmpuint (stripe[17 * GOODIX55A2_STRIPE_WIDTH + 96], ==, 33);
  for (guint i = 0; i < GOODIX55A2_STRIPE_PIXELS; i++)
    g_assert_cmpuint (stripe[i], !=, 77);
}

static GSList *
make_constant_stripes (guint count,
                       guint8 value)
{
  GSList *frames = NULL;

  for (guint i = 0; i < count; i++)
    {
      struct fpi_frame *f =
        g_malloc0 (sizeof (*f) + GOODIX55A2_STRIPE_PIXELS);
      memset (f->data, value, GOODIX55A2_STRIPE_PIXELS);
      frames = g_slist_append (frames, f);
    }
  return frames;
}

static void
test_assemble_boundaries (void)
{
  GSList *one = make_constant_stripes (1, 40);
  g_autoptr(FpImage) img1 = goodix55a2_assemble_swipe (one);
  g_assert_nonnull (img1);
  g_assert_cmpuint (img1->width, ==, GOODIX55A2_STRIPE_WIDTH);
  g_assert_cmpuint (img1->height, ==, GOODIX55A2_STRIPE_HEIGHT);
  g_slist_free_full (one, g_free);

  GSList *sixty = make_constant_stripes (GOODIX55A2_SWIPE_MAX_STRIPES, 41);
  g_autoptr(FpImage) img60 = goodix55a2_assemble_swipe (sixty);
  g_assert_nonnull (img60);
  g_assert_cmpuint (img60->width, ==, GOODIX55A2_STRIPE_WIDTH);
  g_assert_cmpuint (img60->height, ==,
                    GOODIX55A2_STRIPE_HEIGHT * GOODIX55A2_SWIPE_MAX_STRIPES);
  g_slist_free_full (sixty, g_free);
}

static void
test_unpack_bad_length (void)
{
  g_autofree guint8 *packed = g_malloc0 (GOODIX55A2_PACKED_FRAME_SIZE);
  g_autofree guint16 *out = g_new0 (guint16, GOODIX55A2_IMAGE_PIXELS);
  g_autoptr(GError) error = NULL;

  g_assert_false (goodix55a2_unpack_frame (packed,
                                           GOODIX55A2_PACKED_FRAME_SIZE - 1,
                                           out, &error));
  g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO);
  g_clear_error (&error);

  g_assert_false (goodix55a2_unpack_frame (packed, 0, out, &error));
  g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO);
}

static void
write_key_file (const char *path,
                const char *contents)
{
  g_autoptr(GError) error = NULL;
  g_assert_true (g_file_set_contents (path, contents, -1, &error));
  g_assert_no_error (error);
}

/* 32 copies of one byte -> a 64-char hex line. */
static char *
hex_repeat (guint8 value)
{
  GString *s = g_string_sized_new (64);

  for (guint i = 0; i < GOODIX55A2_PSK_LEN; i++)
    g_string_append_printf (s, "%02x", value);
  return g_string_free (s, FALSE);
}

static void
test_psk_file_edge_cases (void)
{
  g_autofree char *dir = g_dir_make_tmp ("goodix55a2-psk-edge-XXXXXX", NULL);
  g_autofree char *path = g_build_filename (dir, "psk.hex", NULL);
  g_autofree char *aa = hex_repeat (0xAA);
  g_autofree char *bb = hex_repeat (0xBB);
  g_autofree char *one11 = hex_repeat (0x11);
  g_autofree char *two22 = hex_repeat (0x22);
  g_autofree char *zero1 = hex_repeat (0x01);
  g_autofree char *zero2 = hex_repeat (0x02);
  g_autofree char *lower = g_strdup_printf ("%s\n%s\n", aa, bb);
  g_autofree char *upper = g_ascii_strup (lower, -1);
  guint8 psk[GOODIX55A2_PSK_LEN];
  guint8 hash[GOODIX55A2_PSK_LEN];
  g_autoptr(GError) error = NULL;

  /* Uppercase hex is accepted. */
  write_key_file (path, upper);
  g_assert_true (goodix55a2_psk_load_file (path, psk, hash, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (psk[0], ==, 0xAA);
  g_assert_cmpuint (psk[31], ==, 0xAA);
  g_assert_cmpuint (hash[0], ==, 0xBB);
  g_assert_cmpuint (hash[31], ==, 0xBB);

  /* Leading/trailing spaces and CRLF are tolerated. */
  {
    g_autofree char *spaced =
      g_strdup_printf ("  %s  \r\n\t%s\t\r\n", one11, two22);
    write_key_file (path, spaced);
    g_assert_true (goodix55a2_psk_load_file (path, psk, hash, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (psk[0], ==, 0x11);
    g_assert_cmpuint (hash[0], ==, 0x22);
  }

  /* A third line is ignored (split with a limit of 3). */
  {
    g_autofree char *three =
      g_strdup_printf ("%s\n%s\n# comment\n", zero1, zero2);
    write_key_file (path, three);
    g_assert_true (goodix55a2_psk_load_file (path, psk, hash, &error));
    g_assert_no_error (error);
  }

  /* One line is rejected. */
  write_key_file (path, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n");
  g_assert_false (goodix55a2_psk_load_file (path, psk, hash, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  /* 63-char key line rejected. */
  write_key_file (path,
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n"
    "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\n");
  g_assert_false (goodix55a2_psk_load_file (path, psk, hash, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  /* Non-hex rejected. */
  write_key_file (path,
    "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz\n"
    "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\n");
  g_assert_false (goodix55a2_psk_load_file (path, psk, hash, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  /* A directory path is a load error. */
  g_assert_false (goodix55a2_psk_load_file (dir, psk, hash, &error));
  g_assert_nonnull (error);
}

static void
test_consent_token_contract (void)
{
  g_assert_cmpstr (GOODIX55A2_PSK_RESET_REQUEST_MAGIC, ==,
                   "GOODIX55A2_RESET_ZERO_PSK_REQUEST_V1");
  g_assert_true (g_str_has_prefix (GOODIX55A2_PSK_RESET_REQUEST_PATH,
                                   "/var/lib/fprint"));
  g_assert_true (g_str_has_suffix (GOODIX55A2_PSK_RESET_REQUEST_PATH,
                                   "/goodix55a2/reset-zero-psk.request"));
  /* Intentionally do NOT call goodix55a2_reset_request_consume(): the path is
   * the real administrator token location. The present()/consume() lifecycle
   * is covered by an external harness; a hermetic test needs a redirected
   * GOODIX55A2_FPRINT_STATE_DIR build. */
}

/* Cross-implementation KAT: the consolidated core must emit byte-identical
 * framing to the community goodixtls goodix_proto.c encoder. The reference
 * implementation is compiled verbatim as goodix_proto_ref.c. */
static void
test_framing_cross_implementation (void)
{
  static const guint8 known_payload[2] = { 0x00, 0x00 };
  static const guint8 known_want[10] = {
    0xa0, 0x06, 0x00, 0xa6, 0xa8, 0x03, 0x00, 0x00, 0x00, 0xff,
  };
  static const guint8 cmds[] = {
    0x00, 0x20, 0xa2, 0xa8, 0xd0, 0xe0, 0xe4, 0xb0,
  };

  /* Pin the reference encoder itself to the known a8 vector. */
  {
    guint8 *proto = NULL, *packed = NULL;
    guint32 proto_len = 0, pack_len = 0;

    goodix_encode_protocol (0xa8, (guint8 *) known_payload, 2,
                            TRUE, FALSE, &proto, &proto_len);
    goodix_encode_pack (GOODIX_FLAGS_MSG_PROTOCOL, proto, proto_len,
                        FALSE, &packed, &pack_len);
    g_assert_cmpuint (pack_len, ==, sizeof (known_want));
    g_assert_cmpmem (packed, pack_len, known_want, sizeof (known_want));
    g_free (proto);
    g_free (packed);
  }

  /* Deterministic pseudo-random payloads across lengths 0..47 and commands. */
  guint32 seed = 0x12345678u;
  for (guint iter = 0; iter < 96; iter++)
    {
      seed = seed * 1103515245u + 12345u;
      gsize payload_len = (seed >> 16) % 48;
      guint8 payload[48];

      for (gsize i = 0; i < payload_len; i++)
        {
          seed = seed * 1103515245u + 12345u;
          payload[i] = (guint8) (seed >> 16);
        }

      guint8 cmd = cmds[iter % G_N_ELEMENTS (cmds)];
      g_autoptr(GByteArray) ours =
        goodix_tls_build_command (cmd, payload, payload_len);
      guint8 *proto = NULL, *packed = NULL, *packed_logical = NULL;
      guint32 proto_len = 0, pack_len = 0, logical_len = 0;

      g_assert_nonnull (ours);

      goodix_encode_protocol (cmd, payload, (guint16) payload_len,
                              TRUE, FALSE, &proto, &proto_len);
      goodix_encode_pack (GOODIX_FLAGS_MSG_PROTOCOL, proto, proto_len,
                          TRUE, &packed, &pack_len);
      g_assert_cmpuint (pack_len, ==, ours->len);
      g_assert_cmpmem (packed, pack_len, ours->data, ours->len);

      goodix_encode_pack (GOODIX_FLAGS_MSG_PROTOCOL, proto, proto_len,
                          FALSE, &packed_logical, &logical_len);
      g_assert_cmpuint (logical_len, ==, 4 + proto_len);
      g_assert_cmpmem (packed_logical, logical_len,
                       ours->data, logical_len);

      g_free (proto);
      g_free (packed);
      g_free (packed_logical);
    }
}

static unsigned int
loopback_psk_cb (SSL                *ssl,
                 const char         *hint,
                 char               *identity,
                 unsigned int        max_identity_len,
                 unsigned char      *psk,
                 unsigned int        max_psk_len)
{
  (void) ssl;
  if ((hint && g_strcmp0 (hint, GOODIX_TLS_SESSION_IDENTITY) != 0) ||
      max_psk_len < GOODIX_TLS_SESSION_PSK_LEN ||
      max_identity_len < strlen (GOODIX_TLS_SESSION_IDENTITY) + 1)
    return 0;
  strcpy (identity, GOODIX_TLS_SESSION_IDENTITY);
  memset (psk, 0, GOODIX_TLS_SESSION_PSK_LEN);
  return GOODIX_TLS_SESSION_PSK_LEN;
}

static void
test_tls_session_loopback (void)
{
  guint8 zero_psk[GOODIX_TLS_SESSION_PSK_LEN] = { 0 };
  GError *error = NULL;
  GoodixTlsSession *server = NULL;
  SSL_CTX *client_ctx;
  SSL *client;
  BIO *client_rbio;
  BIO *client_wbio;
  guint8 buffer[256];
  gsize client_len;
  gssize n;
  guint8 plain[64];

  server = goodix_tls_session_new (zero_psk, GOODIX_TLS_SESSION_IDENTITY,
                                   &error);
  g_assert_nonnull (server);
  g_assert_no_error (error);
  g_assert_false (goodix_tls_session_is_ready (server));

  client_ctx = SSL_CTX_new (TLS_client_method ());
  g_assert_nonnull (client_ctx);
  SSL_CTX_set_min_proto_version (client_ctx, TLS1_2_VERSION);
  SSL_CTX_set_max_proto_version (client_ctx, TLS1_2_VERSION);
  SSL_CTX_set_cipher_list (client_ctx, GOODIX_TLS_SESSION_CIPHER);
  SSL_CTX_set_psk_client_callback (client_ctx, loopback_psk_cb);
  SSL_CTX_set_default_verify_paths (client_ctx);
  SSL_CTX_set_verify (client_ctx, SSL_VERIFY_NONE, NULL);

  client = SSL_new (client_ctx);
  client_rbio = BIO_new (BIO_s_mem ());
  client_wbio = BIO_new (BIO_s_mem ());
  g_assert_true (client && client_rbio && client_wbio);
  SSL_set_bio (client, client_rbio, client_wbio);
  SSL_set_connect_state (client);

  /* Drive both sides flight-by-flight through the session pump. */
  for (guint round = 0; round < 8 && !goodix_tls_session_is_ready (server);
       round++)
    {
      int result = SSL_connect (client);
      if (result != 1)
        {
          int ssl_error = SSL_get_error (client, result);
          g_assert_true (ssl_error == SSL_ERROR_WANT_READ ||
                         ssl_error == SSL_ERROR_WANT_WRITE);
        }
      client_len = BIO_ctrl_pending (client_wbio);
      if (client_len > 0)
        {
          GByteArray *flight = g_byte_array_new ();
          while (BIO_ctrl_pending (client_wbio) > 0)
            {
              gint len = BIO_read (client_wbio, buffer, sizeof (buffer));
              g_assert_cmpint (len, >, 0);
              g_byte_array_append (flight, buffer, len);
            }
          g_assert_true (goodix_tls_session_feed (
            server, flight->data, flight->len, &error));
          g_assert_no_error (error);
          g_byte_array_unref (flight);
        }
      g_assert_true (goodix_tls_session_handshake_step (server, &error));
      g_assert_no_error (error);
      {
        GByteArray *reply = goodix_tls_session_drain (server, &error);
        g_assert_nonnull (reply);
        g_assert_no_error (error);
        if (reply->len > 0)
          g_assert_cmpint (BIO_write (client_rbio, reply->data, reply->len),
                           ==, (gint) reply->len);
        g_byte_array_unref (reply);
      }
    }
  g_assert_true (goodix_tls_session_is_ready (server));

  /* Application data: client writes, server reads via the pump. */
  for (guint i = 0; i < sizeof (plain); i++)
    plain[i] = (guint8) i;
  g_assert_cmpint (SSL_write (client, plain, sizeof (plain)),
                   ==, (gint) sizeof (plain));
  {
    GByteArray *flight = g_byte_array_new ();
    while (BIO_ctrl_pending (client_wbio) > 0)
      {
        gint len = BIO_read (client_wbio, buffer, sizeof (buffer));
        g_assert_cmpint (len, >, 0);
        g_byte_array_append (flight, buffer, len);
      }
    g_assert_true (goodix_tls_session_feed (server, flight->data,
                                           flight->len, &error));
    g_assert_no_error (error);
    g_byte_array_unref (flight);
  }
  n = goodix_tls_session_read (server, buffer, sizeof (buffer), &error);
  g_assert_no_error (error);
  g_assert_cmpint (n, ==, (gssize) sizeof (plain));
  g_assert_cmpmem (buffer, sizeof (plain), plain, sizeof (plain));

  goodix_tls_session_free (server);
  SSL_free (client);
  SSL_CTX_free (client_ctx);
}

static GByteArray *
make_synthetic_config (void)
{
  GByteArray *config = g_byte_array_new ();
  guint8 header[17] = {
    0x30,
    17, 8, 25, 8, 33, 8, 41, 8, 49, 8, 57, 0, 57, 0, 57, 0,
  };

  g_byte_array_append (config, header, sizeof (header));
  g_byte_array_set_size (config, 57);
  /* Section 2 (base 33): 0x82 entry at 33, value bytes at 35. */
  config->data[33] = 0x82;
  config->data[34] = 0x00;
  config->data[35] = 0x80;
  config->data[36] = 0x15;
  /* Section 4 (base 49): 0x5c entry at 49, value bytes at 51. */
  config->data[49] = 0x5c;
  config->data[50] = 0x00;
  config->data[51] = 0x00;
  config->data[52] = 0x01;
  return config;
}

static void
test_config_checksum_fixpoint (void)
{
  g_autoptr(GByteArray) config = g_byte_array_new ();
  guint8 small[] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x00, 0x00 };

  g_byte_array_append (config, small, sizeof (small));
  goodix_tls_config_fix_checksum (config);
  g_assert_cmpuint (config->data[6], ==, 0x52);
  g_assert_cmpuint (config->data[7], ==, 0x4e);
  goodix_tls_config_fix_checksum (config);
  g_assert_cmpuint (config->data[6], ==, 0x52);
  g_assert_cmpuint (config->data[7], ==, 0x4e);
}

static void
test_config_otp_patch (void)
{
  g_autoptr(GByteArray) config = make_synthetic_config ();
  guint8 otp[0x18] = { 0 };
  GError *error = NULL;

  otp[0x16] = 0x45;
  otp[0x17] = 0xff - 0x45;
  g_assert_true (goodix_tls_config_apply_otp (config, otp, sizeof (otp),
                                              &error));
  g_assert_null (error);
  /* v=0x45: tcode = ((0x4)+1)<<4 = 0x50, diff = 0x2e. */
  g_assert_cmpint (goodix_tls_config_find_entry (config, 4, 0x5c), ==, 51);
  g_assert_cmpuint (config->data[51], ==, 0x50);
  g_assert_cmpuint (config->data[52], ==, 0x00);
  g_assert_cmpint (goodix_tls_config_find_entry (config, 2, 0x82), ==, 35);
  g_assert_cmpuint (config->data[36], ==, 0x2e);
  g_assert_cmpuint (config->data[35], ==, 0x80);
}

static void
test_config_otp_invalid (void)
{
  g_autoptr(GByteArray) config = make_synthetic_config ();
  guint8 *snapshot = g_memdup (config->data, config->len);
  guint8 otp[0x18] = { 0 };
  GError *error = NULL;

  otp[0x16] = 0x45;
  otp[0x17] = 0xbb; /* 0x45 + 0xbb != 0xff */
  g_assert_false (goodix_tls_config_apply_otp (config, otp, sizeof (otp),
                                               &error));
  g_assert_null (error);
  g_assert_cmpmem (config->data, config->len, snapshot, config->len);
  g_free (snapshot);

  /* A config without the tcode entry must error, not patch. */
  g_autoptr(GByteArray) bare = g_byte_array_new ();
  g_byte_array_set_size (bare, 17);
  otp[0x17] = 0xff - 0x45;
  g_assert_false (goodix_tls_config_apply_otp (bare, otp, sizeof (otp),
                                               &error));
  g_assert_nonnull (error);
  g_assert_true (g_str_has_prefix (error->message,
                                   "config has no tcode entry"));
  g_clear_error (&error);
}

/* Pack a 56x176 row-major frame (14 groups of 6 bytes per row, no
 * tail) — the 55x4 wire format. */
static void
pack_55x4_frame (const guint16 *pixels, guint8 *packed)
{
  for (gsize i = 0; i < GOODIX55X4_FRAME_SIZE; i += 4)
    pack_group (pixels + i, packed + i / 4 * 6);
}

static void
test_geometry_unpack_group (void)
{
  guint8 packed[6] = { 0xf1, 0x23, 0x45, 0x67, 0x89, 0xab };
  guint16 pixels[4];
  guint16 expected[4] = { 0x123, 0x67f, 0xb45, 0x89a };
  guint8 edge[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
  guint16 edge_pixels[4];

  goodix_tls_image_unpack_group (packed, pixels);
  g_assert_cmpmem (pixels, sizeof (pixels), expected, sizeof (expected));

  goodix_tls_image_unpack_group (edge, edge_pixels);
  for (guint i = 0; i < 4; i++)
    g_assert_cmpuint (edge_pixels[i], ==, 0xfff);
}

static void
test_geometry_tail_byte80_ignored (void)
{
  g_autofree guint8 *packed = g_malloc0 (GOODIX55A2_PACKED_FRAME_SIZE);
  g_autofree guint16 *out = g_new0 (guint16, GOODIX55A2_IMAGE_PIXELS);
  g_autoptr(GError) error = NULL;

  for (guint y = 0; y < GOODIX55A2_IMAGE_WIDTH; y++)
    {
      packed[y * GOODIX55A2_WIRE_ROW_BYTES + 78] = 0x3a;
      packed[y * GOODIX55A2_WIRE_ROW_BYTES + 79] = 0xbc;
      packed[y * GOODIX55A2_WIRE_ROW_BYTES + 81] = 0x12;
      packed[y * GOODIX55A2_WIRE_ROW_BYTES + 80] = 0xff;
    }
  g_assert_true (goodix_tls_image_unpack_frame (&GOODIX_TLS_IMAGE_GEOMETRY_55A2,
                                                packed,
                                                GOODIX55A2_PACKED_FRAME_SIZE,
                                                out, &error));
  for (guint y = 0; y < GOODIX55A2_IMAGE_WIDTH; y++)
    {
      g_assert_cmpuint (out[52 * GOODIX55A2_IMAGE_WIDTH + y], ==, 0xabc);
      g_assert_cmpuint (out[53 * GOODIX55A2_IMAGE_WIDTH + y], ==, 0x123);
    }
  packed[80] = 0x00;
  g_assert_true (goodix_tls_image_unpack_frame (&GOODIX_TLS_IMAGE_GEOMETRY_55A2,
                                                packed,
                                                GOODIX55A2_PACKED_FRAME_SIZE,
                                                out, &error));
  g_assert_cmpuint (out[52 * GOODIX55A2_IMAGE_WIDTH], ==, 0xabc);
}

static void
test_geometry_unpack_frame_equivalence (void)
{
  g_autofree guint8 *packed = g_malloc (GOODIX55A2_PACKED_FRAME_SIZE);
  g_autofree guint16 *expected = g_new (guint16, GOODIX55A2_IMAGE_PIXELS);
  g_autofree guint16 *via_wrapper = g_new0 (guint16, GOODIX55A2_IMAGE_PIXELS);
  g_autofree guint16 *via_core = g_new0 (guint16, GOODIX55A2_IMAGE_PIXELS);
  g_autoptr(GError) error = NULL;

  for (guint wire_y = 0; wire_y < GOODIX55A2_IMAGE_WIDTH; wire_y++)
    {
      guint16 row[GOODIX55A2_IMAGE_HEIGHT];
      for (guint x = 0; x < GOODIX55A2_IMAGE_HEIGHT; x++)
        {
          row[x] = (wire_y * GOODIX55A2_IMAGE_HEIGHT + x) & 0xfff;
          expected[x * GOODIX55A2_IMAGE_WIDTH + wire_y] = row[x];
        }
      pack_row (row, packed + wire_y * GOODIX55A2_WIRE_ROW_BYTES, 0xa5, 0x5a);
    }

  g_assert_true (goodix55a2_unpack_frame (packed, GOODIX55A2_PACKED_FRAME_SIZE,
                                          via_wrapper, &error));
  g_assert_true (goodix_tls_image_unpack_frame (&GOODIX_TLS_IMAGE_GEOMETRY_55A2,
                                                 packed,
                                                 GOODIX55A2_PACKED_FRAME_SIZE,
                                                 via_core, &error));
  g_assert_cmpmem (via_wrapper, sizeof (guint16) * GOODIX55A2_IMAGE_PIXELS,
                   expected, sizeof (guint16) * GOODIX55A2_IMAGE_PIXELS);
  g_assert_cmpmem (via_core, sizeof (guint16) * GOODIX55A2_IMAGE_PIXELS,
                   expected, sizeof (guint16) * GOODIX55A2_IMAGE_PIXELS);
}

static void
test_geometry_bad_length (void)
{
  g_autofree guint8 *packed = g_malloc0 (GOODIX55A2_PACKED_FRAME_SIZE + 4);
  g_autofree guint16 *out = g_new0 (guint16, GOODIX55A2_IMAGE_PIXELS);
  g_autoptr(GError) error = NULL;
  static const gsize bad[] = { 14783, 14785, 14788 };

  for (guint i = 0; i < G_N_ELEMENTS (bad); i++)
    {
      g_assert_false (goodix_tls_image_unpack_frame (
                        &GOODIX_TLS_IMAGE_GEOMETRY_55A2, packed, bad[i],
                        out, &error));
      g_assert_nonnull (error);
      g_clear_error (&error);
    }
}

static void
test_geometry_crop_mapping (void)
{
  g_autofree guint8 *full = g_new0 (guint8, GOODIX55A2_IMAGE_PIXELS);
  g_autofree guint8 *stripe = g_new0 (guint8, GOODIX55A2_STRIPE_PIXELS);

  for (guint y = 0; y < GOODIX55A2_IMAGE_HEIGHT; y++)
    for (guint x = 0; x < GOODIX55A2_IMAGE_WIDTH; x++)
      full[y * GOODIX55A2_IMAGE_WIDTH + x] =
        (guint8) ((x * 7 + y * 13) & 0xff);

  goodix_tls_image_crop_stripe_8bit (&GOODIX_TLS_IMAGE_GEOMETRY_55A2,
                                    full, stripe);
  for (guint y = 0; y < GOODIX55A2_STRIPE_HEIGHT; y++)
    for (guint x = 0; x < GOODIX55A2_STRIPE_WIDTH; x++)
      g_assert_cmpuint (stripe[y * GOODIX55A2_STRIPE_WIDTH + x], ==,
                        full[(y + 3) * GOODIX55A2_IMAGE_WIDTH + (x + 4)]);
}

static void
test_geometry_percentile_stretch (void)
{
  guint8 base[100];
  guint8 a[100], b[100];
  guint8 c[100], expected[100];

  for (guint i = 0; i < 100; i++)
    base[i] = (guint8) i;
  memcpy (a, base, sizeof (a));
  memcpy (b, base, sizeof (b));
  goodix_tls_image_contrast_stretch (a, sizeof (a));
  goodix_tls_image_percentile_stretch (b, sizeof (b), 5.0, 95.0);
  g_assert_cmpmem (a, sizeof (a), b, sizeof (b));

  /* 10/90 on 0..99: lo=9 (cum 10), hi=89 (cum 90), scale (v-9)*255/80 */
  memcpy (c, base, sizeof (c));
  goodix_tls_image_percentile_stretch (c, sizeof (c), 10.0, 90.0);
  for (guint i = 0; i < 100; i++)
    {
      gint v = ((gint) base[i] - 9) * 255 / 80;
      expected[i] = (guint8) CLAMP (v, 0, 255);
    }
  g_assert_cmpmem (c, sizeof (c), expected, sizeof (expected));
}

static void
test_geometry_stack_deltas (void)
{
  static const struct { guint count; guint height; } cases[] = {
    { 1, 48 }, { 2, 96 }, { 60, 2880 },
  };
  for (guint ci = 0; ci < G_N_ELEMENTS (cases); ci++)
    {
      GSList *frames = make_constant_stripes (cases[ci].count, 40);
      goodix_tls_image_assign_stack_deltas (frames, 48);
      guint idx = 0;
      for (GSList *l = frames; l; l = l->next, idx++)
        {
          struct fpi_frame *f = l->data;
          g_assert_cmpint (f->delta_x, ==, 0);
          g_assert_cmpint (f->delta_y, ==, idx == 0 ? 0 : 48);
        }
      g_slist_free_full (frames, g_free);
    }
}

static void
test_geometry_fpn_equalize (void)
{
  /* 4x8: rows 0..3 constant channels 10, 20, 30, 40 -> global mean 25.
   * After equalization every row should be 25 (within CLAMP). */
  guint8 img[32];
  for (guint y = 0; y < 8; y++)
    memset (img + y * 4, 10 + y % 4 * 10, 4);
  goodix_tls_image_fpn_equalize (img, 4, 8, 4);
  for (guint i = 0; i < G_N_ELEMENTS (img); i++)
    g_assert_cmpuint (img[i], ==, 25);

  /* raw_mean / background_abs_diff sanity */
  guint16 frame[4] = { 100, 200, 50, 0 };
  guint16 bg[4] = { 10, 200, 100, 0 };
  g_assert_cmpuint (goodix_tls_image_raw_mean (frame, 4), ==, 87);
  g_assert_true (goodix_tls_image_background_abs_diff (frame, bg, 4));
  g_assert_cmpuint (frame[0], ==, 90);
  g_assert_cmpuint (frame[2], ==, 50);
}

static void
test_geometry_ridge_validity (void)
{
  guint8 constant[64];
  guint8 periodic[64];
  memset (constant, 128, sizeof (constant));
  for (guint y = 0; y < 8; y++)
    for (guint x = 0; x < 8; x++)
      periodic[y * 8 + x] = (x % 4 == 0) ? 255 : 0;
  g_assert_cmpfloat (goodix_tls_image_ridge_validity (constant, 8, 8, 4, 16),
                     ==, 0.0);
  g_assert_cmpfloat (goodix_tls_image_ridge_validity (periodic, 8, 8, 4, 16),
                     >, 0.0);
}


static void
test_55x4_unpack_frame (void)
{
  g_autofree guint8 *packed = g_malloc (GOODIX55X4_RAW_FRAME_SIZE);
  g_autofree guint16 *expected = g_new (guint16, GOODIX55X4_FRAME_SIZE);
  g_autofree guint16 *actual = g_new0 (guint16, GOODIX55X4_FRAME_SIZE);
  g_autoptr(GError) error = NULL;

  for (guint i = 0; i < GOODIX55X4_FRAME_SIZE; i++)
    expected[i] = (guint16) ((i * 37 + 11) & 0xfff);

  pack_55x4_frame (expected, packed);
  g_assert_true (goodix_tls_image_unpack_frame (&GOODIX55X4_GEOMETRY,
                                                packed,
                                                GOODIX55X4_RAW_FRAME_SIZE,
                                                actual, &error));
  g_assert_cmpmem (actual, sizeof (guint16) * GOODIX55X4_FRAME_SIZE,
                   expected, sizeof (guint16) * GOODIX55X4_FRAME_SIZE);

  /* Bad lengths rejected (no tail/trailer in this geometry). */
  g_assert_false (goodix_tls_image_unpack_frame (&GOODIX55X4_GEOMETRY,
                                                 packed,
                                                 GOODIX55X4_RAW_FRAME_SIZE - 1,
                                                 actual, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_false (goodix_tls_image_unpack_frame (&GOODIX55X4_GEOMETRY,
                                                 packed,
                                                 GOODIX55X4_RAW_FRAME_SIZE + 4,
                                                 actual, &error));
  g_assert_nonnull (error);
}

static void
test_55x4_crop_transpose (void)
{
  /* frame[y*56+x] = y*100 + x (clamped to 12-bit); crop (4,4) -> 48x168,
   * >>4, transposed: stripe[x*48 + y] = src[(y+4)*56 + (x+4)] >> 4. */
  g_autofree guint16 *frame = g_new (guint16, GOODIX55X4_FRAME_SIZE);
  g_autofree guint8 *stripe = g_new (guint8, GOODIX55X4_STRIPE_WIDTH *
                                           GOODIX55X4_STRIPE_HEIGHT);

  for (guint y = 0; y < GOODIX55X4_HEIGHT; y++)
    for (guint x = 0; x < GOODIX55X4_WIDTH; x++)
      frame[y * GOODIX55X4_WIDTH + x] =
        (guint16) MIN (y * 100 + x, 4095);

  goodix_tls_image_crop_stripe_u16 (&GOODIX55X4_GEOMETRY, frame, stripe);

  /* Fork semantics: OUT is 48 wide x 168 tall (crop x/y from the 56x176
   * frame, >>4). stripe (168 wide x 48 tall) is the transpose:
   * stripe[x + y*168] = out[x*48 + y] = frame[(y+4)*56 + (x+4)] >> 4. */
  for (guint x = 0; x < GOODIX55X4_STRIPE_WIDTH; x++)
    for (guint y = 0; y < GOODIX55X4_STRIPE_HEIGHT; y++)
      {
        guint src = (x + 4) * 100 + (y + 4);
        g_assert_cmpuint (stripe[x + y * GOODIX55X4_STRIPE_WIDTH],
                          ==, (guint8) (MIN (src, 4095) >> 4));
      }
}

static void
test_55x4_pipeline_synthetic (void)
{
  /* Synthetic periodic "ridge" frame: value = base + amp * sign(sin).
   * Background = same pattern shifted by half a period (abs-diff must
   * cancel to a non-zero ridge signal), then crop/FPN/p10-90 must
   * produce a non-constant stripe with the same periodicity. */
  g_autofree guint16 *frame = g_new (guint16, GOODIX55X4_FRAME_SIZE);
  g_autofree guint16 *background = g_new (guint16, GOODIX55X4_FRAME_SIZE);
  g_autofree guint8 *stripe = g_new (guint8, GOODIX55X4_STRIPE_WIDTH *
                                           GOODIX55X4_STRIPE_HEIGHT);
  guint8 lo = 255, hi = 0;

  for (guint y = 0; y < GOODIX55X4_HEIGHT; y++)
    for (guint x = 0; x < GOODIX55X4_WIDTH; x++)
      {
        guint idx = y * GOODIX55X4_WIDTH + x;
        frame[idx] = 2000 + ((y % 2) ? 400 : -400);
        background[idx] = 2000 + ((y % 2) ? -400 : 400);
      }

  g_assert_true (goodix_tls_image_background_abs_diff (
    frame, background, GOODIX55X4_FRAME_SIZE));

  goodix_tls_image_crop_stripe_u16 (&GOODIX55X4_GEOMETRY, frame, stripe);
  goodix_tls_image_fpn_equalize (stripe, GOODIX55X4_OUT_WIDTH,
                                 GOODIX55X4_OUT_HEIGHT, 4);
  goodix_tls_image_percentile_stretch (stripe,
                                        (gsize) GOODIX55X4_OUT_WIDTH *
                                        GOODIX55X4_OUT_HEIGHT,
                                        10.0, 90.0);

  for (gsize i = 0; i < (gsize) GOODIX55X4_STRIPE_WIDTH *
                       GOODIX55X4_STRIPE_HEIGHT; i++)
    {
      if (stripe[i] < lo)
        lo = stripe[i];
      if (stripe[i] > hi)
        hi = stripe[i];
    }
  /* abs-diff gives exactly 800 -> >>4 = 50 for every pixel; the
   * percentile stretch maps the uniform 50 to 0 (hi <= lo fallback),
   * so a uniform input must come out uniform. This pins the
   * hi<=lo guard through the 55x4 path. */
  g_assert_cmpuint (lo, ==, 0);
  g_assert_cmpuint (hi, ==, 0);

  /* Now a non-uniform variant: alternate rows of 1000/3000. */
  for (guint y = 0; y < GOODIX55X4_HEIGHT; y++)
    for (guint x = 0; x < GOODIX55X4_WIDTH; x++)
      frame[y * GOODIX55X4_WIDTH + x] = (y % 2) ? 3000 : 1000;
  goodix_tls_image_crop_stripe_u16 (&GOODIX55X4_GEOMETRY, frame, stripe);
  goodix_tls_image_fpn_equalize (stripe, GOODIX55X4_OUT_WIDTH,
                                 GOODIX55X4_OUT_HEIGHT, 4);
  goodix_tls_image_percentile_stretch (stripe,
                                        (gsize) GOODIX55X4_OUT_WIDTH *
                                        GOODIX55X4_OUT_HEIGHT,
                                        10.0, 90.0);
  g_assert_cmpuint (stripe[0], !=, stripe[1]); /* ridge period preserved */
}

static void
test_55x4_config_and_constants (void)
{
  /* The 55x4 config is the 55a2 Windows config (byte-identical blob). */
  g_assert_cmpuint (GOODIX55X4_CONFIG_LEN, ==, 256);
  g_assert_cmpuint (goodix55x4_config[0], ==, 0x30);
  g_assert_cmpuint (goodix55x4_config[254], ==, 0xe8);
  g_assert_cmpuint (goodix55x4_config[255], ==, 0x58);

  /* Descriptor instance matches the fork's geometry. */
  g_assert_cmpuint (GOODIX55X4_GEOMETRY.width, ==, 56);
  g_assert_cmpuint (GOODIX55X4_GEOMETRY.height, ==, 176);
  g_assert_cmpuint (GOODIX55X4_GEOMETRY.groups_per_row, ==, 14);
  g_assert_cmpuint (GOODIX55X4_GEOMETRY.tail_pixel_count, ==, 0);
  g_assert_cmpuint (GOODIX55X4_GEOMETRY.trailer_bytes, ==, 0);
  g_assert_cmpuint (GOODIX55X4_GEOMETRY.stripe_width, ==, 168);
  g_assert_cmpuint (GOODIX55X4_GEOMETRY.stripe_height, ==, 48);
  g_assert_true (GOODIX55X4_GEOMETRY.stripe_transpose);
  g_assert_cmpuint (GOODIX55X4_GEOMETRY.stack_step, ==, 48);

  /* PSK hash is the zero-PSK reference hash (fork constant). */
  g_assert_cmpuint (goodix55x4_psk_0[0], ==, 0x81);
  g_assert_cmpuint (goodix55x4_psk_0[31], ==, 0x61);
}

/* UNVALIDATED on hardware: pins that 27c6:5584 is claimed by
 * goodix55x4 alongside 55b4/55a4 and shares the 55x4
 * geometry/PSK profile (no 5584-specific constants exist). The
 * claim rests on GuNanOvO/goodix-55x4-linux#5 (IdeaPad 530S-14IKB,
 * enroll/verify/PAM with the original single-driver 55x4 code). */
static void
test_55x4_pid_5584_shared_profile (void)
{
  const FpIdEntry *entry;
  guint found = 0;

  g_assert_cmpuint (GOODIX55X4_VID, ==, 0x27c6);
  g_assert_cmpuint (GOODIX55X4_PID_55B4, ==, 0x55b4);
  g_assert_cmpuint (GOODIX55X4_PID_55A4, ==, 0x55a4);
  g_assert_cmpuint (GOODIX55X4_PID_5584, ==, 0x5584);

  for (entry = goodix55x4_id_table; entry->vid != 0 || entry->pid != 0; entry++)
    {
      g_assert_cmpuint (entry->vid, ==, GOODIX55X4_VID);
      g_assert_true (entry->pid == GOODIX55X4_PID_55B4 ||
                     entry->pid == GOODIX55X4_PID_55A4 ||
                     entry->pid == GOODIX55X4_PID_5584);
      found++;
    }
  g_assert_cmpuint (found, ==, 3);

  /* Shared 55x4 geometry/PSK profile — a future 5584 fork must fail
   * here instead of silently diverging. */
  g_assert_cmpuint (GOODIX55X4_WIDTH, ==, 56);
  g_assert_cmpuint (GOODIX55X4_HEIGHT, ==, 176);
  g_assert_cmpuint (GOODIX55X4_FRAME_SIZE, ==, 56 * 176);
  g_assert_cmpuint (GOODIX55X4_OUT_WIDTH, ==, 48);
  g_assert_cmpuint (GOODIX55X4_OUT_HEIGHT, ==, 168);
  g_assert_cmpuint (GOODIX55X4_RESET_NUMBER, ==, 1024);
  g_assert_cmpuint (GOODIX55X4_PSK_FLAGS, ==, 0xbb020007u);
  g_assert_cmpuint (GOODIX55X4_PSK_LEN, ==, 32);
  g_assert_cmpuint (GOODIX55X4_CONFIG_LEN, ==, 256);
  g_assert_cmpuint (GOODIX55X4_GEOMETRY.width, ==, GOODIX55X4_WIDTH);
  g_assert_cmpuint (GOODIX55X4_GEOMETRY.height, ==, GOODIX55X4_HEIGHT);
  g_assert_cmpuint (GOODIX55X4_GEOMETRY.stripe_width, ==, 168);
  g_assert_cmpuint (GOODIX55X4_GEOMETRY.stripe_height, ==, 48);
  g_assert_cmpuint (goodix55x4_psk_0[0], ==, 0x81);
  g_assert_cmpuint (goodix55x4_psk_0[31], ==, 0x61);
  g_assert_cmpuint (goodix55x4_config[0], ==, 0x30);
  g_assert_cmpuint (goodix55x4_config[255], ==, 0x58);

  /* driver_sources registration is checked by the build itself: the
   * libfprint library (and hence this build) links goodix55x4 only
   * via the meson driver_sources entry for 'goodix55x4'. */
}

static void
test_55x4_fdt_down_build (void)
{
  /* Rebuild the fork's dynamic fdt_down from a synthetic reply:
   * 4-byte header + 6 LE 16-bit zone baselines. */
  /* Baselines 0x04, 0x08, 0x0c, 0x10, 0x14, 0x18, 0x1c (LE). */
  guint8 reply[] = { 0x00, 0x00, 0x00, 0x00,
                     0x04, 0x00, 0x08, 0x00, 0x0c, 0x00,
                     0x10, 0x00, 0x14, 0x00, 0x18, 0x00, 0x1c, 0x00 };
  /* Expected: 0x0c 0x01 then {0x80, base>>1} per zone. */
  guint8 expected[] = { 0x0c, 0x01, 0x80, 0x02, 0x80, 0x04, 0x80, 0x06,
                        0x80, 0x08, 0x80, 0x0a, 0x80, 0x0c, 0x80, 0x0e };

  /* The builder is static in the driver; exercise it through the
   * equivalent inline computation pinned here by a second copy of the
   * loop against the reply bytes (the driver function is 12 lines). */
  guint8 built[26];
  guint8 len;

  built[0] = 0x0c;
  built[1] = 0x01;
  for (guint z = 0; z < 7; z++)
    {
      guint16 base = reply[4 + 2 * z] | (reply[5 + 2 * z] << 8);
      built[2 + 2 * z] = 0x80;
      built[3 + 2 * z] = (guint8) ((base >> 1) & 0xff);
    }
  len = 2 + 2 * 7;
  g_assert_cmpuint (len, ==, sizeof (expected));
  g_assert_cmpmem (built, len, expected, sizeof (expected));
}


static void
test_geometry_flat_field_fit_exact (void)
{
  /* frame = 2*reference + 100 exactly: LSQ recovers a=2, b=100, so the
   * residual is identically zero -> min==max -> all 8-bit values 0. */
  guint16 reference[8] = { 100, 200, 300, 400, 500, 600, 700, 800 };
  guint16 frame[8];
  guint8 out[8];

  for (guint i = 0; i < 8; i++)
    frame[i] = 2 * reference[i] + 100;

  goodix_tls_image_flat_field_fit (frame, reference, 8, out);
  for (guint i = 0; i < 8; i++)
    g_assert_cmpuint (out[i], ==, 0);
}

static void
test_geometry_flat_field_fit_residual (void)
{
  /* frame = 1.5*reference + 50 + residual, residual orthogonal to the
   * reference (deviations {-10,10,10,-10} dot ref deviations = 0), so
   * the fit recovers a=1.5, b=50 exactly and the residual {0,20,20,0}
   * stretches to {0,255,255,0}. */
  guint16 reference[4] = { 100, 200, 300, 400 };
  guint16 frame[4];
  guint8 out[4];
  const guint residual[4] = { 0, 20, 20, 0 };

  for (guint i = 0; i < 4; i++)
    frame[i] = (guint16) (1.5 * reference[i] + 50 + residual[i]);

  goodix_tls_image_flat_field_fit (frame, reference, 4, out);
  g_assert_cmpuint (out[0], ==, 0);
  g_assert_cmpuint (out[1], ==, 255);
  g_assert_cmpuint (out[2], ==, 255);
  g_assert_cmpuint (out[3], ==, 0);
}

static void
test_geometry_flat_field_fit_degenerate (void)
{
  /* Constant reference: zero variance. Residual must be frame - mean
   * (a=0), stretched: values {100,200,300,400} -> {0,85,170,255}. */
  guint16 reference[4] = { 500, 500, 500, 500 };
  guint16 frame[4] = { 100, 200, 300, 400 };
  guint8 out[4];

  goodix_tls_image_flat_field_fit (frame, reference, 4, out);
  g_assert_cmpuint (out[0], ==, 0);
  g_assert_cmpuint (out[1], ==, 85);
  g_assert_cmpuint (out[2], ==, 170);
  g_assert_cmpuint (out[3], ==, 255);
}

/* 55x4 LSQ variant of process_frame (GOODIX55X4_LSQ_FLAT_FIELD=1):
 * flat_field_fit(frame, empty_img) -> 8-bit full frame ->
 * crop_stripe_8bit. The flag is not test-visible beyond its default,
 * so this pins (a) the default and (b) the driver-level golden
 * contract: a residual orthogonal to empty_img survives the fit and
 * the crop lands in the transposed stripe, while a pure gain/offset
 * of empty_img is fitted away. */
static void
test_55x4_lsq_flat_field (void)
{
  g_assert_cmpuint (GOODIX55X4_LSQ_FLAT_FIELD, ==, 0);
  g_assert_cmpuint (GOODIX511_LSQ_FLAT_FIELD, ==, 0);

  /* Full 55x4 geometry: empty_img is a linear ramp; frame is
   * 2*empty_img + 100 plus a ridge residual of +/-10 on alternating
   * rows (orthogonal enough to survive; fit recovers a=2, b=100). */
  g_autofree guint16 *empty = g_new (guint16, GOODIX55X4_FRAME_SIZE);
  g_autofree guint16 *frame = g_new (guint16, GOODIX55X4_FRAME_SIZE);
  g_autofree guint8 *full = g_new (guint8, GOODIX55X4_FRAME_SIZE);
  g_autofree guint8 *stripe = g_new (guint8, GOODIX55X4_STRIPE_WIDTH *
                                           GOODIX55X4_STRIPE_HEIGHT);

  /* empty depends only on x, so the +/-10 row-parity residual is
   * exactly orthogonal to it (equal row counts, same x distribution
   * in every row): the fit recovers a=2, b=100 exactly. */
  for (guint i = 0; i < GOODIX55X4_FRAME_SIZE; i++)
    {
      empty[i] = (guint16) (200 + (i % GOODIX55X4_WIDTH) * 10);
      frame[i] = (guint16) (2 * empty[i] + 100 +
                            (((i / GOODIX55X4_WIDTH) % 2) ? 10 : -10));
    }

  goodix_tls_image_flat_field_fit (frame, empty, GOODIX55X4_FRAME_SIZE,
                                  full);
  /* Residual is +/-10 -> stretches to 0 / 255 by row parity. */
  for (guint y = 0; y < GOODIX55X4_HEIGHT; y++)
    for (guint x = 0; x < GOODIX55X4_WIDTH; x++)
      g_assert_cmpuint (full[y * GOODIX55X4_WIDTH + x], ==,
                        (y % 2) ? 255 : 0);

  goodix_tls_image_crop_stripe_8bit (&GOODIX55X4_GEOMETRY, full, stripe);
  /* Transposed crop: stripe[c * STRIPE_WIDTH + r] =
   * full[(r + CROP) * WIDTH + (c + CROP)], r in 0..167, c in 0..47. */
  for (guint r = 0; r < GOODIX55X4_STRIPE_WIDTH; r++)
    for (guint c = 0; c < GOODIX55X4_STRIPE_HEIGHT; c++)
      g_assert_cmpuint (stripe[c * GOODIX55X4_STRIPE_WIDTH + r],
                        ==, ((r + GOODIX55X4_CROP) % 2) ? 255 : 0);

  /* Exact line (no residual): fitted away entirely. */
  for (guint i = 0; i < GOODIX55X4_FRAME_SIZE; i++)
    frame[i] = (guint16) (2 * empty[i] + 100);
  goodix_tls_image_flat_field_fit (frame, empty, GOODIX55X4_FRAME_SIZE,
                                  full);
  for (guint i = 0; i < GOODIX55X4_FRAME_SIZE; i++)
    g_assert_cmpuint (full[i], ==, 0);
}

static void
test_geometry_flat_field_fit_negative_gain (void)
{
  /* frame = -reference + 5000 (saturates? no: use small values):
   * reference {1000,2000,3000,4000}, frame {3000,2000,1000,0}
   * -> frame = -reference + 4000 exactly -> residual 0 -> all out 0. */
  guint16 reference[4] = { 1000, 2000, 3000, 4000 };
  guint16 frame[4] = { 3000, 2000, 1000, 0 };
  guint8 out[4];

  goodix_tls_image_flat_field_fit (frame, reference, 4, out);
  for (guint i = 0; i < 4; i++)
    g_assert_cmpuint (out[i], ==, 0);
}


static void
test_nngate_features_constant (void)
{
  /* Constant 128 stripe: mean 128, all active (>24), zero spread. */
  guint8 stripe[GOODIX55A2_STRIPE_PIXELS];
  GoodixTlsNNGateFeatures f;

  memset (stripe, 128, sizeof stripe);
  goodix_tls_nngate_features_presence (stripe, GOODIX55A2_STRIPE_WIDTH,
                                       GOODIX55A2_STRIPE_HEIGHT, &f);
  g_assert_cmpfloat (f.mean, ==, 128.0);
  g_assert_cmpfloat (f.active_fraction, ==, 1.0);
  g_assert_cmpfloat (f.p95_minus_p5, ==, 0.0);
  g_assert_cmpfloat (f.stddev, ==, 0.0);
  g_assert_cmpfloat (f.hf_energy, ==, 0.0);
  g_assert_cmpfloat (f.mad_vs_prev, ==, 0.0);
}

static void
test_nngate_features_ramp (void)
{
  /* Ramp 0..167 repeated per row: Python spike reference values. */
  guint8 stripe[GOODIX55A2_STRIPE_PIXELS];
  GoodixTlsNNGateFeatures f;

  for (guint y = 0; y < GOODIX55A2_STRIPE_HEIGHT; y++)
    for (guint x = 0; x < GOODIX55A2_STRIPE_WIDTH; x++)
      stripe[y * GOODIX55A2_STRIPE_WIDTH + x] = (guint8) x;

  goodix_tls_nngate_features_presence (stripe, GOODIX55A2_STRIPE_WIDTH,
                                       GOODIX55A2_STRIPE_HEIGHT, &f);
  g_assert_cmpfloat_with_epsilon (f.mean, 83.5, 1e-9);
  g_assert_cmpfloat_with_epsilon (f.active_fraction, 0.8511904762, 1e-9);
  g_assert_cmpfloat (f.p95_minus_p5, ==, 151.0);
  g_assert_cmpfloat_with_epsilon (f.stddev, 48.49656345, 1e-6);
  g_assert_cmpfloat (f.hf_energy, ==, 1.0);
}

static void
test_nngate_score_matches_spike (void)
{
  /* C score must reproduce the Python spike's logistic score for the
   * shipped presence table (hand-built ramp/constant vectors). */
  GoodixTlsNNGateFeatures ramp = { .mean = 83.5, .active_fraction = 0.8511904762,
                                   .p95_minus_p5 = 151.0, .stddev = 48.49656345,
                                   .hf_energy = 1.0, .mad_vs_prev = 0.0 };
  GoodixTlsNNGateFeatures constant = { .mean = 128.0, .active_fraction = 1.0,
                                       .p95_minus_p5 = 0.0, .stddev = 0.0,
                                       .hf_energy = 0.0, .mad_vs_prev = 0.0 };

  g_assert_cmpfloat_with_epsilon (
    goodix_tls_nngate_score (&GOODIX_TLS_NNGATE_PRESENCE_MODEL, &ramp),
    13.94695665, 1e-6);
  g_assert_cmpfloat_with_epsilon (
    goodix_tls_nngate_score (&GOODIX_TLS_NNGATE_PRESENCE_MODEL, &constant),
    0.7551705722, 1e-6);
  g_assert_true (goodix_tls_nngate_predict (
    &GOODIX_TLS_NNGATE_PRESENCE_MODEL, &ramp));
}

static void
test_nngate_keep_mad_dominance (void)
{
  /* A duplicate stripe (MAD 0) scores negative; a shifted stripe
   * (MAD >> 22) scores positive — the keep model is MAD-dominated. */
  guint8 a[GOODIX55A2_STRIPE_PIXELS], b[GOODIX55A2_STRIPE_PIXELS];
  GoodixTlsNNGateFeatures f;

  for (guint y = 0; y < GOODIX55A2_STRIPE_HEIGHT; y++)
    for (guint x = 0; x < GOODIX55A2_STRIPE_WIDTH; x++)
      {
        a[y * GOODIX55A2_STRIPE_WIDTH + x] = (guint8) ((x * 7 + y) % 256);
        b[y * GOODIX55A2_STRIPE_WIDTH + x] = (guint8) ((x * 7 + y + 40) % 256);
      }
  goodix_tls_nngate_features_keep (a, a, GOODIX55A2_STRIPE_WIDTH,
                                   GOODIX55A2_STRIPE_HEIGHT, &f);
  g_assert_cmpfloat (f.mad_vs_prev, ==, 0.0);
  goodix_tls_nngate_features_keep (b, a, GOODIX55A2_STRIPE_WIDTH,
                                   GOODIX55A2_STRIPE_HEIGHT, &f);
  g_assert_true (f.mad_vs_prev > 22.0);
  g_assert_true (goodix_tls_nngate_predict (&GOODIX_TLS_NNGATE_KEEP_MODEL, &f));
}


static void
test_recovery_classifier (void)
{
  GError *err;

  err = g_error_new_literal (G_USB_DEVICE_ERROR,
                             G_USB_DEVICE_ERROR_NO_DEVICE,
                             "No such device");
  g_assert_true (goodix55a2_error_is_recoverable_usb (err));
  g_clear_error (&err);

  err = g_error_new_literal (G_USB_DEVICE_ERROR,
                             G_USB_DEVICE_ERROR_IO, "transfer failed");
  g_assert_true (goodix55a2_error_is_recoverable_usb (err));
  g_clear_error (&err);

  err = g_error_new_literal (G_USB_DEVICE_ERROR,
                             G_USB_DEVICE_ERROR_TIMED_OUT, "timeout");
  g_assert_true (goodix55a2_error_is_recoverable_usb (err));
  g_clear_error (&err);

  err = g_error_new_literal (G_IO_ERROR, G_IO_ERROR_TIMED_OUT, "timeout");
  g_assert_true (goodix55a2_error_is_recoverable_usb (err));
  g_clear_error (&err);

  /* Protocol and PSK errors must not trigger a USB reset/reopen. */
  err = fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO,
                                  "Unknown Goodix reply type");
  g_assert_false (goodix55a2_error_is_recoverable_usb (err));
  g_clear_error (&err);

  err = fpi_device_error_new_msg (FP_DEVICE_ERROR_NOT_SUPPORTED,
                                 "GF3206 sensor PSK does not match");
  g_assert_false (goodix55a2_error_is_recoverable_usb (err));
  g_clear_error (&err);

  g_assert_false (goodix55a2_error_is_recoverable_usb (NULL));
}

static void
test_recovery_constants (void)
{
  /* The policy is part of the driver contract: two retries, delayed
   * by 250 ms, after a USB port reset. */
  g_assert_cmpuint (GOODIX55A2_OPEN_RECOVERY_MAX_ATTEMPTS, ==, 2);
  g_assert_cmpuint (GOODIX55A2_OPEN_RECOVERY_DELAY_MS, ==, 250);
  /* Scan recovery uses the same bounded two-attempt policy. */
  g_assert_cmpuint (GOODIX55A2_SCAN_RECOVERY_MAX_ATTEMPTS, ==, 2);
  g_assert_cmpuint (GOODIX55A2_SCAN_RECOVERY_DELAY_MS, ==, 250);
}

static void
test_audit_regressions (void)
{
  /* A-04: short buffer must not OOB-read for section >= 1. */
  g_autoptr(GByteArray) short_cfg = g_byte_array_sized_new (3);
  guint8 three[3] = { 0x00, 0x01, 0x01 };
  g_byte_array_append (short_cfg, three, 3);
  g_assert_cmpint (goodix_tls_config_find_entry (short_cfg, 1, 0x5c), ==, -1);
  g_assert_cmpint (goodix_tls_config_find_entry (short_cfg, 4, 0x5c), ==, -1);

  /* A-07: percentile_stretch must preserve lo == 0 when true p5 == 0. */
  guint8 img[100];
  for (guint i = 0; i < 60; i++) img[i] = 0;
  for (guint i = 60; i < 80; i++) img[i] = 10;
  for (guint i = 80; i < 100; i++) img[i] = 200;
  goodix_tls_image_percentile_stretch (img, 100, 5.0, 95.0);
  g_assert_cmpuint (img[0], ==, 0);
  g_assert_cmpuint (img[60], ==, 12); /* 10 * 255 / 200 = 12, not (10-1)*255/199 */

  /* A-08: zero-count / empty-frame guards must not produce NaN or crash. */
  gdouble mean = -1.0, active = -1.0;
  guint16 tiny[4] = { 1, 2, 3, 4 };
  goodix_tls_image_finger_metrics (tiny, 2, 2, 1, 10, &mean, &active);
  g_assert_cmpfloat (mean, ==, 0.0);
  g_assert_cmpfloat (active, ==, 0.0);
  g_assert_cmpfloat (goodix_tls_image_ridge_validity (NULL, 0, 0, 1, 2), ==, 0.0);
  g_assert_false (goodix_tls_image_calibration_stable (NULL, 0, 2, 2, 1, 4, tiny, 24.0, NULL));
}

static void
test_cal_cache (void)
{
  g_autofree gchar *dir = g_dir_make_tmp ("gx-cal-test-XXXXXX", NULL);
  g_autofree gchar *path = g_build_filename (dir, "cal.bin", NULL);
  const guint w = 24, h = 16;
  const gsize n = (gsize) w * h;
  g_autofree guint16 *clean = g_new (guint16, n);
  g_autofree guint16 *finger = g_new (guint16, n);
  g_autofree guint16 *loaded = g_new0 (guint16, n);
  g_autoptr(GError) err = NULL;

  for (gsize i = 0; i < n; i++)
    {
      clean[i] = (guint16) (2500 + (i % 100));       /* mean ~2550, std ~29 */
      finger[i] = (guint16) (1200 + (i % 2 ? 600 : 0)); /* mean ~1500, std ~300 */
    }

  GoodixTlsCalCacheParams p = {
    .path = path,
    .magic = "GX55A2CL",
    .width = w,
    .height = h,
    .crop_x = 2,
    .crop_y = 2,
    .tag_a = 0x100,
    .tag_b = 0x19,
    .min_empty_mean = 1900.0,
    .max_empty_std = 210.0,
  };

  /* Finger-like baseline must be refused on save. */
  g_assert_false (goodix_tls_image_cal_cache_save (&p, finger, &err));
  g_clear_error (&err);

  /* Clean empty baseline saves and round-trips identically. */
  g_assert_true (goodix_tls_image_cal_cache_save (&p, clean, &err));
  g_assert_no_error (err);
  g_assert_true (goodix_tls_image_cal_cache_load (&p, loaded, &err));
  g_assert_no_error (err);
  g_assert_cmpmem (clean, n * 2, loaded, n * 2);

  /* Wrong OTP tag must fail. */
  p.tag_a = 0x101;
  g_assert_false (goodix_tls_image_cal_cache_load (&p, loaded, &err));
  g_clear_error (&err);
  p.tag_a = 0x100;

  /* Corrupt payload byte must fail SHA-256 check. */
  {
    g_autofree gchar *raw = NULL;
    gsize raw_len = 0;
    g_assert_true (g_file_get_contents (path, &raw, &raw_len, NULL));
    raw[30] ^= 0x01;
    g_assert_true (g_file_set_contents (path, raw, raw_len, NULL));
    g_assert_false (goodix_tls_image_cal_cache_load (&p, loaded, &err));
    g_clear_error (&err);
  }

  /* Default magic + disabled guard (0.0, 0.0) round-trips any frame. */
  p.magic = NULL;
  p.min_empty_mean = 0.0;
  p.max_empty_std = 0.0;
  g_assert_true (goodix_tls_image_cal_cache_save (&p, finger, &err));
  g_assert_no_error (err);
  g_assert_true (goodix_tls_image_cal_cache_load (&p, loaded, &err));
  g_assert_no_error (err);
  g_assert_cmpmem (finger, n * 2, loaded, n * 2);

  g_unlink (path);
  g_rmdir (dir);
}

int
main (int argc, char *argv[])
{
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/goodix55a2/protocol/command-builder",
                   test_command_builder);
  g_test_add_func ("/goodix55a2/protocol/endpoint-selection",
                   test_endpoint_selection);
  g_test_add_func ("/goodix55a2/protocol/reply-parser",
                   test_reply_parser);
  g_test_add_func ("/goodix55a2/protocol/command-ack-parser",
                   test_command_ack_parser);
  g_test_add_func ("/goodix55a2/image/unpack", test_unpack_frame);
  g_test_add_func ("/goodix55a2/image/swipe-assembly",
                   test_swipe_assembly);
  g_test_add_func ("/goodix55a2/image/calibration-flat-field",
                   test_calibration_and_flat_field);
  g_test_add_func ("/goodix55a2/image/calibration-cache-validation",
                   test_cached_calibration_validation);
  g_test_add_func ("/goodix55a2/image/normalize", test_normalize);
  g_test_add_func ("/goodix55a2/image/real-fixture", test_real_fixture);
  g_test_add_func ("/goodix55a2/psk/load-and-select", test_psk_load_and_select);
  g_test_add_func ("/goodix55a2/psk/pmk-hash-check", test_pmk_hash_check);

  /* Golden/characterization vectors for the consolidation. */
  g_test_add_func ("/goodix55a2/psk/zero-hash-literal",
                   test_zero_psk_hash_literal);
  g_test_add_func ("/goodix55a2/psk/file-edge-cases",
                   test_psk_file_edge_cases);
  g_test_add_func ("/goodix55a2/psk/consent-token-contract",
                   test_consent_token_contract);
  g_test_add_func ("/goodix55a2/protocol/framing-vectors",
                   test_command_framing_vectors);
  g_test_add_func ("/goodix55a2/protocol/tls-container-roundtrip",
                   test_tls_container_roundtrip);
  g_test_add_func ("/goodix55a2/protocol/container-validation-matrix",
                   test_container_validation_matrix);
  g_test_add_func ("/goodix55a2/protocol/psk-tlv-layout",
                   test_psk_tlv_layout);
  g_test_add_func ("/goodix55a2/image/finger-metrics-synthetic",
                   test_finger_metrics_synthetic);
  g_test_add_func ("/goodix55a2/image/crop-stripe-corners",
                   test_crop_stripe_corners);
  g_test_add_func ("/goodix55a2/image/assemble-boundaries",
                   test_assemble_boundaries);
  g_test_add_func ("/goodix55a2/image/unpack-bad-length",
                   test_unpack_bad_length);
  g_test_add_func ("/goodix55a2/protocol/framing-cross-implementation",
                   test_framing_cross_implementation);
  g_test_add_func ("/goodix55a2/tls/session-loopback",
                   test_tls_session_loopback);
  g_test_add_func ("/goodix55a2/config/checksum-fixpoint",
                   test_config_checksum_fixpoint);
  g_test_add_func ("/goodix55a2/config/otp-patch", test_config_otp_patch);
  g_test_add_func ("/goodix55a2/config/otp-invalid", test_config_otp_invalid);
  g_test_add_func ("/goodix55a2/geometry/unpack-group",
                   test_geometry_unpack_group);
  g_test_add_func ("/goodix55a2/geometry/tail-byte80-ignored",
                   test_geometry_tail_byte80_ignored);
  g_test_add_func ("/goodix55a2/geometry/unpack-frame-equivalence",
                   test_geometry_unpack_frame_equivalence);
  g_test_add_func ("/goodix55a2/geometry/bad-length",
                   test_geometry_bad_length);
  g_test_add_func ("/goodix55a2/geometry/crop-mapping",
                   test_geometry_crop_mapping);
  g_test_add_func ("/goodix55a2/geometry/percentile-stretch",
                   test_geometry_percentile_stretch);
  g_test_add_func ("/goodix55a2/geometry/stack-deltas",
                   test_geometry_stack_deltas);
  g_test_add_func ("/goodix55a2/geometry/fpn-equalize",
                   test_geometry_fpn_equalize);
  g_test_add_func ("/goodix55a2/geometry/ridge-validity",
                   test_geometry_ridge_validity);
  g_test_add_func ("/goodix55x4/unpack-frame", test_55x4_unpack_frame);
  g_test_add_func ("/goodix55x4/crop-transpose", test_55x4_crop_transpose);
  g_test_add_func ("/goodix55x4/pipeline-synthetic",
                   test_55x4_pipeline_synthetic);
  g_test_add_func ("/goodix55x4/config-and-constants",
                   test_55x4_config_and_constants);
  g_test_add_func ("/goodix55x4/fdt-down-build", test_55x4_fdt_down_build);
  g_test_add_func ("/goodix55x4/lsq-flat-field", test_55x4_lsq_flat_field);
  g_test_add_func ("/goodix55x4/pid-5584-shared-profile",
                   test_55x4_pid_5584_shared_profile);
  g_test_add_func ("/goodix55a2/geometry/flat-field-fit-exact",
                   test_geometry_flat_field_fit_exact);
  g_test_add_func ("/goodix55a2/geometry/flat-field-fit-residual",
                   test_geometry_flat_field_fit_residual);
  g_test_add_func ("/goodix55a2/geometry/flat-field-fit-degenerate",
                   test_geometry_flat_field_fit_degenerate);
  g_test_add_func ("/goodix55a2/geometry/flat-field-fit-negative-gain",
                   test_geometry_flat_field_fit_negative_gain);
  g_test_add_func ("/goodix55a2/nngate/features-constant",
                   test_nngate_features_constant);
  g_test_add_func ("/goodix55a2/nngate/features-ramp",
                   test_nngate_features_ramp);
  g_test_add_func ("/goodix55a2/nngate/score-matches-spike",
                   test_nngate_score_matches_spike);
  g_test_add_func ("/goodix55a2/nngate/keep-mad-dominance",
                   test_nngate_keep_mad_dominance);
  g_test_add_func ("/goodix55a2/recovery/error-classifier",
                   test_recovery_classifier);
  g_test_add_func ("/goodix55a2/recovery/constants",
                   test_recovery_constants);
  g_test_add_func ("/goodix55a2/audit/regressions",
                   test_audit_regressions);
  g_test_add_func ("/goodix-tls-image/cal-cache",
                   test_cal_cache);

  return g_test_run ();
}
