/*
 * Goodix GXFP5130 eSPI driver (ACPI GXFP5130:00) — UNVALIDATED ON HARDWARE.
 *
 * Transport is the kernel module's misc char device /dev/gxfp, NOT USB:
 * writes are [gxfp_tx_pkt_hdr][MP payload], reads are [gxfp_tap_hdr]
 * records. The kernel builds/strips the 4-byte MP header and speaks
 * eSPI+IRQ; userspace does TLS-PSK (host is TLS server, PSK-AES128-
 * CBC-SHA256, identity "Client_identity", per-device 32-byte PSK in
 * /var/lib/fprintd/gxfp/psk_raw32.bin, FP_GXFP_PSK override) via the
 * shared goodix-tls-session OpenSSL core — the kernel transports only.
 * Plain commands (TLS_SERVER_INIT 0xD0, GET_IMAGE 0x20) and the
 * Milan/Chicago decoders are upstream gxfpmoc logic (profile).
 * No USB VID/PID is claimed; discovery is via the new
 * FPI_DEVICE_UDEV_SUBTYPE_CHARDEV subtype (misc subsystem, /dev/gxfp).
 *
 * Image: decoded 12-bit u16, dark-frame (FPN) correction on first
 * capture, then global min-max stretch (upstream fpn.c); output
 * 176x54, scaled to 8-bit. SIGFM when built with -Dsigfm=enabled,
 * else NBIS default. Dropped vs upstream: FDT/sensor-cfg flows,
 * device recovery, production/preset-PSK upload, MCU state cmds,
 * mbedtls engine (shared OpenSSL core instead), dark-frame
 * auto-capture on activate (first capture still FPN-corrects once
 * a dark frame exists via change_state CAPTURE handling below).
 *
 * Copyright (C) 2026 (port)
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#define FP_COMPONENT "gxfp5130"

#include "drivers_api.h"
#include "gxfp5130-profile.h"
#include "goodix-tls-session.h"
#ifdef GXFP5130_USE_TOUCH
#include "goodix-touch/goodix-touch-driver.h"
#endif /* GXFP5130_USE_TOUCH */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define GXFP5130_PUMP_DELAY_MS 20
#define GXFP5130_RX_BUF (GXFP5130_TAP_PAYLOAD_MAX + sizeof (Gxfp5130TapHdr))

struct _FpiDeviceGxfp5130 {
  FpImageDevice parent;
  gint fd;
  GoodixTlsSession *tls;
  Gxfp5130PlainSink sink;
  Gxfp5130DecodedImage dark;
  gboolean have_dark;
  GSource *timer_source;
  gboolean active;
  gboolean want_capture;
};

G_DECLARE_FINAL_TYPE (FpiDeviceGxfp5130, fpi_device_gxfp5130, FPI, DEVICE_GXFP5130, FpImageDevice)
G_DEFINE_TYPE (FpiDeviceGxfp5130, fpi_device_gxfp5130, FP_TYPE_IMAGE_DEVICE)

static void schedule_pump (FpiDeviceGxfp5130 *self);
static void pump_cb (FpDevice *device, gpointer user_data);

static void
send_packet (FpiDeviceGxfp5130 *self, guint8 mp_type, const guint8 *payload, gsize len)
{
  guint8 buf[sizeof (Gxfp5130TxPktHdr) + GXFP5130_TX_PAYLOAD_MAX];
  gssize n = gxfp5130_build_tx_packet (mp_type, payload, len, buf, sizeof (buf));
  if (n > 0 && self->fd >= 0)
    (void) write (self->fd, buf, (gsize) n);
}

static void
send_frame (FpiDeviceGxfp5130 *self, guint8 mp_type, guint8 cmd,
            const guint8 *payload, gsize payload_len)
{
  guint8 frame[64];
  gssize n = gxfp5130_build_frame (cmd, payload, payload_len, frame, sizeof (frame));
  if (n > 0)
    send_packet (self, mp_type, frame, (gsize) n);
}

static void
schedule_pump (FpiDeviceGxfp5130 *self)
{
  if (!self->timer_source)
    self->timer_source = fpi_device_add_timeout (FP_DEVICE (self), GXFP5130_PUMP_DELAY_MS, pump_cb, self, NULL);
}

static void
emit_image (FpiDeviceGxfp5130 *self, Gxfp5130DecodedImage *img)
{
  FpImage *fp_img;
  if (!gxfp5130_fpn_correct (img->pixels, img->rows, img->cols,
                             self->have_dark ? &self->dark : NULL))
    return;
  fp_img = fp_image_new (img->cols, img->rows);
  for (gsize i = 0; i < (gsize) img->rows * img->cols; i++)
    fp_img->data[i] = (guint8) ((img->pixels[i] * 255u) / 4095u);
#ifdef GXFP5130_USE_TOUCH
  {
    g_autoptr(GError) touch_err = NULL;
    guint nfeats = 0;

    if (!goodix_touch_attach_probe_u16 (fp_img, &GOODIX_TOUCH_PROFILE_GXFP5130,
                                        img->pixels, &nfeats, &touch_err))
      {
        fp_dbg ("gxfp5130 goodix-touch retry (feats=%u%s%s)",
                nfeats, touch_err ? ": " : "",
                touch_err ? touch_err->message : "");
        g_object_unref (fp_img);
        fpi_image_device_retry_scan (FP_IMAGE_DEVICE (self),
                                     FP_DEVICE_RETRY_CENTER_FINGER);
        return;
      }
  }
#endif /* GXFP5130_USE_TOUCH */
  fpi_image_device_image_captured (FP_IMAGE_DEVICE (self), fp_img);
}

static void
handle_plain (FpiDeviceGxfp5130 *self, const guint8 *data, gsize len)
{
  guint8 hdr[5];
  guint8 *body = NULL;
  gsize body_len = 0;
  Gxfp5130DecodedImage img;
  if (!gxfp5130_plain_sink_extract (&self->sink, hdr, &body, &body_len))
    return;
  if (!gxfp5130_decode_image (body, body_len, GXFP5130_DECODE_AUTO, &img))
    {
      g_free (body);
      return;
    }
  g_free (body);
  if (!self->have_dark)
    {
      self->dark = img;
      self->have_dark = TRUE;
      /* First capture is a dark reference (upstream activate flow);
       * keep pumping so the next capture is a real image. */
      schedule_pump (self);
      return;
    }
  emit_image (self, &img);
  gxfp5130_decoded_image_free (&img);
  self->want_capture = FALSE;
  if (self->active)
    schedule_pump (self);
}

static void
pump_cb (FpDevice *device, gpointer user_data)
{
  FpiDeviceGxfp5130 *self = FPI_DEVICE_GXFP5130 (user_data);
  struct pollfd pfd = { .fd = self->fd, .events = POLLIN };
  gint r;
  self->timer_source = NULL;
  if (self->fd < 0)
    return;
  r = poll (&pfd, 1, 0);
  if (r > 0 && (pfd.revents & POLLIN))
    {
      guint8 buf[GXFP5130_RX_BUF];
      ssize_t n = read (self->fd, buf, sizeof (buf));
      if (n > 0)
        {
          Gxfp5130TapHdr hdr;
          const guint8 *payload;
          gsize payload_len;
          if (gxfp5130_parse_tap_record (buf, (gsize) n, &hdr, &payload, &payload_len))
            {
              if (hdr.type == GXFP5130_MP_TYPE_TLS && self->tls && payload_len)
                {
                  g_autoptr(GError) error = NULL;
                  if (goodix_tls_session_feed (self->tls, payload, payload_len, &error) &&
                      goodix_tls_session_handshake_step (self->tls, &error))
                    {
                      GByteArray *flight = goodix_tls_session_drain (self->tls, &error);
                      if (flight)
                        {
                          send_packet (self, GXFP5130_MP_TYPE_TLS, flight->data, flight->len);
                          g_byte_array_free (flight, TRUE);
                        }
                      if (goodix_tls_session_is_ready (self->tls) && !self->have_dark)
                        {
                          /* TLS up: request first (dark) image. */
                          guint8 p[2] = { 0x01, 0x00 };
                          send_frame (self, GXFP5130_MP_TYPE_CMD, GXFP5130_CMD_GET_IMAGE, p, sizeof (p));
                        }
                      else if (goodix_tls_session_is_ready (self->tls) && self->want_capture)
                        {
                          guint8 p[2] = { 0x01, 0x00 };
                          send_frame (self, GXFP5130_MP_TYPE_CMD, GXFP5130_CMD_GET_IMAGE, p, sizeof (p));
                          self->want_capture = FALSE;
                        }
                      else if (goodix_tls_session_is_ready (self->tls))
                        {
                          guint8 plain[8192];
                          gssize got = goodix_tls_session_read (self->tls, plain, sizeof (plain), &error);
                          if (got > 0)
                            gxfp5130_plain_scan (plain, (gsize) got, &self->sink);
                        }
                    }
                }
              else if (hdr.type == GXFP5130_MP_TYPE_CMD && self->tls)
                {
                  /* Plain command replies (ACK etc.) during handshake:
                   * feed TLS only; nothing else to do. */
                }
            }
        }
    }
  if (self->active)
    schedule_pump (self);
}

static void
gxfp5130_img_open (FpImageDevice *dev)
{
  FpiDeviceGxfp5130 *self = FPI_DEVICE_GXFP5130 (dev);
  const gchar *path = fpi_device_get_udev_data (FP_DEVICE (self), FPI_DEVICE_UDEV_SUBTYPE_CHARDEV);
  const gchar *psk_path = g_getenv ("FP_GXFP_PSK");
  g_autofree gchar *data = NULL;
  gsize len = 0;
  g_autoptr(GError) error = NULL;
  if (!path || !*path)
    {
      g_set_error (&error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "no chardev path from udev enumeration");
      fpi_image_device_open_complete (dev, g_steal_pointer (&error));
      return;
    }
  if (!psk_path || !*psk_path)
    psk_path = GXFP5130_DEFAULT_PSK_PATH;
  if (!g_file_get_contents (psk_path, &data, &len, &error))
    {
      fpi_image_device_open_complete (dev, g_steal_pointer (&error));
      return;
    }
  if (len != GXFP5130_PSK_LEN)
    {
      g_set_error (&error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                   "PSK at '%s' is %zu bytes, expected %d", psk_path, len, GXFP5130_PSK_LEN);
      fpi_image_device_open_complete (dev, g_steal_pointer (&error));
      return;
    }
  self->fd = open (path, O_RDWR | O_CLOEXEC);
  if (self->fd < 0)
    {
      g_set_error (&error, G_IO_ERROR, g_io_error_from_errno (errno), "open %s failed", path);
      fpi_image_device_open_complete (dev, g_steal_pointer (&error));
      return;
    }
  self->tls = goodix_tls_session_new ((const guint8 *) data, GXFP5130_PSK_IDENTITY, &error);
  if (!self->tls)
    {
      close (self->fd);
      self->fd = -1;
      fpi_image_device_open_complete (dev, g_steal_pointer (&error));
      return;
    }
  /* Mirror upstream: flush RXQ, then plain TLS_SERVER_INIT. */
  (void) ioctl (self->fd, GXFP5130_IOCTL_FLUSH_RXQ);
  {
    guint8 p[2] = { 0x00, 0x00 };
    send_frame (self, GXFP5130_MP_TYPE_CMD, GXFP5130_CMD_TLS_SERVER_INIT, p, sizeof (p));
  }
  fpi_image_device_open_complete (dev, NULL);
}

static void
gxfp5130_img_close (FpImageDevice *dev)
{
  FpiDeviceGxfp5130 *self = FPI_DEVICE_GXFP5130 (dev);
  if (self->timer_source)
    {
      g_source_destroy (self->timer_source);
      self->timer_source = NULL;
    }
  self->active = FALSE;
  g_clear_pointer (&self->tls, goodix_tls_session_free);
  if (self->fd >= 0)
    {
      close (self->fd);
      self->fd = -1;
    }
  gxfp5130_plain_sink_reset (&self->sink);
  gxfp5130_decoded_image_free (&self->dark);
  self->have_dark = FALSE;
  fpi_image_device_close_complete (dev, NULL);
}

static void
gxfp5130_activate (FpImageDevice *dev)
{
  FpiDeviceGxfp5130 *self = FPI_DEVICE_GXFP5130 (dev);
  self->active = TRUE;
  fpi_image_device_activate_complete (dev, NULL);
  schedule_pump (self);
}

static void
gxfp5130_deactivate (FpImageDevice *dev)
{
  FpiDeviceGxfp5130 *self = FPI_DEVICE_GXFP5130 (dev);
  self->active = FALSE;
  if (self->timer_source)
    {
      g_source_destroy (self->timer_source);
      self->timer_source = NULL;
    }
  fpi_image_device_deactivate_complete (dev, NULL);
}

static void
gxfp5130_change_state (FpImageDevice *dev, FpiImageDeviceState state)
{
  FpiDeviceGxfp5130 *self = FPI_DEVICE_GXFP5130 (dev);
  if (state == FPI_IMAGE_DEVICE_STATE_CAPTURE)
    {
      if (!self->have_dark)
        return; /* dark capture already requested when TLS came up */
      self->want_capture = TRUE;
      schedule_pump (self);
    }
}

static const FpIdEntry driver_ids[] = {
  /* chardev_acpi_id is matched (lowercased) against the misc device
   * file basename: kernel registers miscdev "gxfp" -> /dev/gxfp. */
  { .udev_types = FPI_DEVICE_UDEV_SUBTYPE_CHARDEV, .chardev_acpi_id = "gxfp" },
  { .udev_types = 0 },
};

static void
fpi_device_gxfp5130_class_init (FpiDeviceGxfp5130Class *klass)
{
  FpDeviceClass *dev_class = FP_DEVICE_CLASS (klass);
  FpImageDeviceClass *img_class = FP_IMAGE_DEVICE_CLASS (klass);
  dev_class->id = FP_COMPONENT;
  dev_class->full_name = "Goodix GXFP5130 eSPI Fingerprint Sensor";
  dev_class->type = FP_DEVICE_TYPE_UDEV;
  dev_class->id_table = driver_ids;
  dev_class->scan_type = FP_SCAN_TYPE_PRESS;
#ifdef GXFP5130_USE_TOUCH
  dev_class->nr_enroll_stages = GOODIX_TOUCH_PROFILE_GXFP5130.enroll_max_frames;
  img_class->algorithm = FPI_PRINT_GOODIX_TOUCH;
#else
  dev_class->nr_enroll_stages = GXFP5130_ENROLL_SAMPLES;
#ifdef HAVE_SIGFM
  img_class->algorithm = FPI_PRINT_SIGFM;
#endif
#endif /* GXFP5130_USE_TOUCH */
  img_class->img_width = GXFP5130_WIDTH;
  img_class->img_height = GXFP5130_HEIGHT;
  img_class->img_open = gxfp5130_img_open;
  img_class->img_close = gxfp5130_img_close;
  img_class->activate = gxfp5130_activate;
  img_class->deactivate = gxfp5130_deactivate;
  img_class->change_state = gxfp5130_change_state;
}

static void
fpi_device_gxfp5130_init (FpiDeviceGxfp5130 *self)
{
  self->fd = -1;
  gxfp5130_plain_sink_reset (&self->sink);
}
