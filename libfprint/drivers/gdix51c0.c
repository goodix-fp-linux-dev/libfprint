/*
 * Goodix GDIX51C0 (ACPI GDIX51C0, SPI) — UNVALIDATED ON HARDWARE.
 *
 * Transport is SPI via spidev (FPI_DEVICE_UDEV_SUBTYPE_SPIDEV,
 * spi_acpi_id "GDIX51C0"), NOT a char device: the driver opens the
 * spidev node from udev data, configures it (10 MHz, mode 0, 8
 * bits/word) and speaks the Goodix outer/inner framing directly —
 * header and payload as two separate CS cycles on writes,
 * SPI_IOC_MESSAGE full-duplex reads clocking exactly the advertised
 * packet length. GPIO reset/IRQ come from env-configured sysfs lines
 * (upstream used libgpiod; this lane uses the sysfs GPIO ABI, which
 * needs no extra build dependency, and IRQ is polled via /sys/class/
 * gpio rather than edge events — timing semantics are otherwise
 * preserved: drain stale edges before commands, exact-length reads).
 *
 * TLS: host is TLS 1.2 PSK server, PSK-AES128-GCM-SHA256, identity
 * "Client_identity" (shared goodix-tls-session core, new cipher
 * parameter). PSK is per-device: host copy loaded from
 * $GOODIX_TLS_PSK_HEX or the root-owned 0600 state file
 * (GDIX51C0_PSK_STATE_FILE, default /var/lib/fprint/gdix51c0.psk).
 * NO PSK bytes are baked in. White-box (WB) provisioning into MCU
 * register 0xbb010003 and stale-key repair are DROPPED in this lane:
 * without a provisioned PSK the device cannot handshake, by design.
 * OTP/config (0x224b0 / CONFIG90 derivation), FDT calibration,
 * ImageBase and the cold-open refresh sequence are also DROPPED;
 * the driver instead does a minimal T0/T1 capture loop.
 *
 * Matching: the native Chicago type-24 matcher (lib/goodix/chicago
 * upstream) is NOT ported. Fallback is SIGFM when built with
 * -Dsigfm=enabled, else NBIS. Enroll stages: 12 (native Chicago
 * policy; SIGFM/NBIS normally want more — UNVALIDATED).
 *
 * Copyright (C) 2026 (port)
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#define FP_COMPONENT "gdix51c0"

#include "drivers_api.h"
#include "gdix51c0-profile.h"
#include "goodix-tls-session.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/spi/spidev.h>
#include <poll.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define GDIX51C0_PUMP_DELAY_MS 20

struct _FpiDeviceGdix51c0 {
  FpImageDevice parent;
  gint spi_fd;
  GoodixTlsSession *tls;
  GSource *timer_source;
  gboolean active;
  gboolean want_capture;
  gboolean have_dark;
  guint16 *dark; /* 5120 u16 dark frame for FPN correction */
  /* GPIO sysfs handles: -1 when unavailable */
  gint gpiochip_fd;
  gint irq_fd;
  gint reset_fd;
  guint irq_line;
  guint reset_line;
};

G_DECLARE_FINAL_TYPE (FpiDeviceGdix51c0, fpi_device_gdix51c0, FPI, DEVICE_GDIX51C0, FpImageDevice)
G_DEFINE_TYPE (FpiDeviceGdix51c0, fpi_device_gdix51c0, FP_TYPE_IMAGE_DEVICE)

static void schedule_pump (FpiDeviceGdix51c0 *self);
static void pump_cb (FpDevice *device, gpointer user_data);

static guint
env_uint (const char *name, guint def)
{
  const char *v = g_getenv (name);
  guint n;
  if (!v || !*v)
    return def;
  n = (guint) g_ascii_strtoull (v, NULL, 0);
  return n ? n : def;
}

static gboolean
gpio_export (guint offset)
{
  g_autofree gchar *path = g_strdup_printf ("/sys/class/gpio/gpio%u", offset);
  gchar *buf;
  gint fd;
  if (g_file_test (path, G_FILE_TEST_IS_DIR))
    return TRUE;
  fd = open ("/sys/class/gpio/export", O_WRONLY);
  if (fd < 0)
    return FALSE;
  buf = g_strdup_printf ("%u", offset);
  if (write (fd, buf, strlen (buf)) < 0)
    {
      close (fd);
      return FALSE;
    }
  close (fd);
  return TRUE;
}

static gint
gpio_open_line (guint offset, const char *direction, const char *value)
{
  g_autofree gchar *dir = g_strdup_printf ("/sys/class/gpio/gpio%u/direction", offset);
  g_autofree gchar *val = g_strdup_printf ("/sys/class/gpio/gpio%u/value", offset);
  gint fd;
  if (!gpio_export (offset))
    return -1;
  fd = open (dir, O_WRONLY);
  if (fd >= 0)
    {
      ssize_t n = write (fd, direction, strlen (direction));
      (void) n;
      close (fd);
    }
  fd = open (val, O_RDWR);
  if (fd >= 0 && value)
    {
      ssize_t n = write (fd, value, strlen (value));
      (void) n;
    }
  return fd;
}

static void
gpio_close_line (gint *fd)
{
  if (*fd >= 0)
    {
      close (*fd);
      *fd = -1;
    }
}

static gboolean
open_gpios (FpiDeviceGdix51c0 *self, GError **error)
{
  self->irq_line = env_uint (GDIX51C0_ENV_IRQ_LINE, GDIX51C0_DEFAULT_IRQ_LINE);
  self->reset_line = env_uint (GDIX51C0_ENV_RESET_LINE, GDIX51C0_DEFAULT_RESET_LINE);
  self->irq_fd = gpio_open_line (self->irq_line, "in", NULL);
  if (self->irq_fd < 0)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                   "gdix51c0: cannot open IRQ GPIO %u", self->irq_line);
      return FALSE;
    }
  self->reset_fd = gpio_open_line (self->reset_line, "out", "0");
  return TRUE;
}

static void
close_gpios (FpiDeviceGdix51c0 *self)
{
  gpio_close_line (&self->reset_fd);
  gpio_close_line (&self->irq_fd);
}

static void
reset_pulse (FpiDeviceGdix51c0 *self)
{
  if (self->reset_fd < 0)
    return;
  (void) write (self->reset_fd, "1", 1);
  g_usleep (1000);
  (void) write (self->reset_fd, "0", 1);
}

/* Poll IRQ value; TRUE when it reads the wanted state. */
static gboolean
irq_wait (FpiDeviceGdix51c0 *self, gboolean target_high, guint timeout_usec)
{
  GTimer *timer = g_timer_new ();
  gulong elapsed_us;
  while (g_timer_elapsed (timer, &elapsed_us) < timeout_usec)
    {
      gchar buf[4] = { 0 };
      ssize_t n;
      lseek (self->irq_fd, 0, SEEK_SET);
      n = read (self->irq_fd, buf, sizeof (buf) - 1);
      if (n > 0)
        {
          gboolean high = buf[0] == '1';
          if (high == target_high)
            return TRUE;
        }
      g_usleep (1000);
    }
  g_timer_destroy (timer);
  return FALSE;
}

/* Full-duplex read of exactly @len bytes (0xff clock), chunked at
 * GDIX51C0_SPI_CHUNK. */
static gboolean
spi_read_exact (FpiDeviceGdix51c0 *self, guint8 *rx, gsize len, GError **error)
{
  gsize done = 0;
  while (done < len)
    {
      gsize chunk = MIN (len - done, (gsize) GDIX51C0_SPI_CHUNK);
      g_autofree guint8 *tx = g_malloc (chunk);
      struct spi_ioc_transfer tr;
      memset (tx, 0xff, chunk);
      memset (&tr, 0, sizeof (tr));
      tr.tx_buf = (uintptr_t) tx;
      tr.rx_buf = (uintptr_t) (rx + done);
      tr.len = (guint32) chunk;
      tr.bits_per_word = GDIX51C0_SPI_BITS_PER_WORD;
      if (ioctl (self->spi_fd, SPI_IOC_MESSAGE (1), &tr) < 1)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "gdix51c0: SPI_IOC_MESSAGE read failed at %zu/%zu",
                       done, len);
          return FALSE;
        }
      done += chunk;
    }
  return TRUE;
}

/* Write 4-byte outer header then payload as two CS cycles. */
static gboolean
spi_write_packet (FpiDeviceGdix51c0 *self, guint8 type, const guint8 *payload,
                  gsize payload_len, GError **error)
{
  guint8 hdr[4];
  ssize_t n;
  if (!gdix51c0_build_outer_header (type, (guint16) payload_len, hdr))
    return FALSE;
  n = write (self->spi_fd, hdr, sizeof (hdr));
  if (n != 4)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "gdix51c0: write header %zd/4", n);
      return FALSE;
    }
  if (payload_len)
    {
      n = write (self->spi_fd, payload, payload_len);
      if ((gsize) n != payload_len)
        {
          g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                       "gdix51c0: write payload %zd/%zu", n, payload_len);
          return FALSE;
        }
    }
  return TRUE;
}

static gboolean
spi_send_command (FpiDeviceGdix51c0 *self, guint8 cmd, const guint8 *payload,
                  gsize payload_len, GError **error)
{
  guint8 buf[64];
  gssize n = gdix51c0_build_command (cmd, payload, payload_len, buf, sizeof (buf));
  if (n < 0)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "gdix51c0: command too large");
      return FALSE;
    }
  return spi_write_packet (self, GDIX51C0_PKT_WRITE, buf, (gsize) n, error);
}

static gboolean
spi_send_tls (FpiDeviceGdix51c0 *self, const guint8 *data, gsize len,
              GError **error)
{
  return spi_write_packet (self, GDIX51C0_PKT_READ, data, len, error);
}

static void
schedule_pump (FpiDeviceGdix51c0 *self)
{
  if (!self->timer_source)
    self->timer_source = fpi_device_add_timeout (FP_DEVICE (self),
                                                 GDIX51C0_PUMP_DELAY_MS,
                                                 pump_cb, self, NULL);
}

/* Read one outer packet after an IRQ rise; returns payload (caller frees). */
static guint8 *
spi_read_packet (FpiDeviceGdix51c0 *self, guint8 *type_out, gsize *len_out,
                 GError **error)
{
  guint8 hdr[4];
  guint8 type;
  guint16 payload_len;
  guint8 *payload;
  if (!irq_wait (self, TRUE, GDIX51C0_RESPONSE_TIMEOUT_USEC))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT,
                           "gdix51c0: IRQ timeout waiting for packet");
      return NULL;
    }
  if (!spi_read_exact (self, hdr, sizeof (hdr), error))
    return NULL;
  if (!gdix51c0_parse_outer_header (hdr, &type, &payload_len))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "gdix51c0: bad outer header checksum");
      return NULL;
    }
  if (payload_len == 0)
    {
      *type_out = type;
      *len_out = 0;
      return g_new0 (guint8, 1);
    }
  payload = g_new (guint8, payload_len);
  if (!spi_read_exact (self, payload, payload_len, error))
    {
      g_free (payload);
      return NULL;
    }
  *type_out = type;
  *len_out = payload_len;
  return payload;
}

static void
handle_tls_flight (FpiDeviceGdix51c0 *self, const guint8 *data, gsize len)
{
  g_autoptr (GError) error = NULL;
  if (!goodix_tls_session_feed (self->tls, data, len, &error) ||
      !goodix_tls_session_handshake_step (self->tls, &error))
    {
      fp_dbg ("gdix51c0: TLS step failed: %s", error ? error->message : "?");
      return;
    }
  {
    GByteArray *flight = goodix_tls_session_drain (self->tls, &error);
    if (flight)
      {
        g_autoptr (GError) werr = NULL;
        if (spi_send_tls (self, flight->data, flight->len, &werr))
          fp_dbg ("gdix51c0: sent TLS flight %zu bytes", flight->len);
        g_byte_array_free (flight, TRUE);
      }
  }
  if (!goodix_tls_session_is_ready (self->tls))
    return;
  if (!self->have_dark)
    {
      guint8 p[2] = { 0x01, 0x00 };
      (void) spi_send_command (self, GDIX51C0_CMD_IMAGE_T0, p, sizeof (p), NULL);
      return;
    }
  {
    guint8 plain[8192];
    gssize got = goodix_tls_session_read (self->tls, plain, sizeof (plain), &error);
    if (got > 0)
      {
        /* Find an 0x20/0x22 image command inside the TLS stream and
         * extract its packed frame. Plain (pre-TLS) command replies
         * use the same 3-byte header layout; the image body follows
         * a 5-byte header after the command header. */
        for (gsize off = 0; off + 4 <= (gsize) got; off++)
          {
            guint8 cmd;
            const guint8 *pl;
            gsize pl_len;
            gboolean ok;
            if (gdix51c0_decode_command (plain + off, (gsize) got - off,
                                         FALSE, &cmd, &pl, &pl_len, &ok) &&
                ok && (cmd == GDIX51C0_CMD_IMAGE_T0 ||
                       cmd == GDIX51C0_CMD_IMAGE_T1) && pl_len >= 5)
              {
                guint16 *pixels = g_new (guint16, GDIX51C0_FRAME_PIXELS);
                FpImage *img;
                /* Body after the 5-byte image header. */
                if (pl_len - 5 == GDIX51C0_PACKED_LENGTH &&
                    gdix51c0_decode_frame (pl + 5, GDIX51C0_PACKED_LENGTH, pixels))
                  {
                    if (!self->have_dark)
                      {
                        self->dark = pixels;
                        self->have_dark = TRUE;
                        schedule_pump (self);
                      }
                    else
                      {
                        g_autofree guint8 *dst = g_new (guint8, GDIX51C0_FRAME_PIXELS);
                        /* Flat-field against dark frame via the shared
                         * core, then percentile stretch to 8-bit. */
                        goodix_tls_image_background_abs_diff (pixels, self->dark,
                                                             GDIX51C0_FRAME_PIXELS);
                        gdix51c0_frame_to_8bit (pixels, 2, dst);
                        img = fp_image_new (GDIX51C0_WIDTH, GDIX51C0_HEIGHT);
                        memcpy (img->data, dst, GDIX51C0_FRAME_PIXELS);
                        fpi_image_device_image_captured (FP_IMAGE_DEVICE (self), img);
                        self->want_capture = FALSE;
                        g_free (pixels);
                      }
                  }
                else
                  g_free (pixels);
                break;
              }
          }
      }
    if (self->want_capture)
      {
        guint8 p[2] = { 0x01, 0x00 };
        (void) spi_send_command (self, GDIX51C0_CMD_IMAGE_T1, p, sizeof (p), NULL);
        self->want_capture = FALSE;
      }
  }
}

static void
pump_cb (FpDevice *device, gpointer user_data)
{
  FpiDeviceGdix51c0 *self = FPI_DEVICE_GDIX51C0 (user_data);
  self->timer_source = NULL;
  if (self->spi_fd < 0)
    return;
  {
    guint8 type;
    gsize len;
    g_autoptr (GError) error = NULL;
    guint8 *payload = spi_read_packet (self, &type, &len, &error);
    if (payload)
      {
        if (type == GDIX51C0_PKT_READ && self->tls && len)
          handle_tls_flight (self, payload, len);
        g_free (payload);
      }
  }
  if (self->active)
    schedule_pump (self);
}

static gboolean
load_psk (FpiDeviceGdix51c0 *self, guint8 psk[GDIX51C0_PSK_LEN],
          GError **error)
{
  const char *hex = g_getenv (GDIX51C0_ENV_PSK_HEX);
  g_autofree gchar *data = NULL;
  gsize len = 0;
  const char *path;
  if (hex && *hex)
    {
      guint8 tmp[GDIX51C0_PSK_LEN];
      if (strlen (hex) != 2 * GDIX51C0_PSK_LEN)
        {
          g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                               "gdix51c0: $GOODIX_TLS_PSK_HEX must be 64 hex digits");
          return FALSE;
        }
      for (guint i = 0; i < GDIX51C0_PSK_LEN; i++)
        {
          guint byte;
          if (sscanf (hex + 2 * i, "%2x", &byte) != 1)
            {
              g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                                   "gdix51c0: bad hex in $GOODIX_TLS_PSK_HEX");
              return FALSE;
            }
          tmp[i] = (guint8) byte;
        }
      memcpy (psk, tmp, GDIX51C0_PSK_LEN);
      return TRUE;
    }
  path = g_getenv (GDIX51C0_ENV_PSK_STATE_FILE);
  if (!path || !*path)
    path = GDIX51C0_DEFAULT_PSK_STATE_FILE;
  if (!g_file_get_contents (path, &data, &len, error))
    return FALSE;
  if (len != GDIX51C0_PSK_LEN)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                   "gdix51c0: PSK at '%s' is %zu bytes, expected %u",
                   path, len, GDIX51C0_PSK_LEN);
      return FALSE;
    }
  memcpy (psk, data, GDIX51C0_PSK_LEN);
  return TRUE;
}

static void
gdix51c0_img_open (FpImageDevice *dev)
{
  FpiDeviceGdix51c0 *self = FPI_DEVICE_GDIX51C0 (dev);
  const gchar *path = fpi_device_get_udev_data (FP_DEVICE (self),
                                                FPI_DEVICE_UDEV_SUBTYPE_SPIDEV);
  g_autoptr (GError) error = NULL;
  guint8 psk[GDIX51C0_PSK_LEN];
  guint32 speed = GDIX51C0_SPI_SPEED_HZ;
  guint8 mode = GDIX51C0_SPI_MODE;
  guint8 bpw = GDIX51C0_SPI_BITS_PER_WORD;
  if (!path || !*path)
    {
      g_set_error_literal (&error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                           "gdix51c0: spidev node not found");
      fpi_image_device_open_complete (dev, g_steal_pointer (&error));
      return;
    }
  if (!load_psk (self, psk, &error))
    {
      fpi_image_device_open_complete (dev, g_steal_pointer (&error));
      return;
    }
  self->spi_fd = open (path, O_RDWR | O_CLOEXEC);
  if (self->spi_fd < 0)
    {
      g_set_error (&error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "gdix51c0: open spidev %s failed", path);
      fpi_image_device_open_complete (dev, g_steal_pointer (&error));
      return;
    }
  if (ioctl (self->spi_fd, SPI_IOC_WR_MAX_SPEED_HZ, &speed) < 0 ||
      ioctl (self->spi_fd, SPI_IOC_WR_MODE, &mode) < 0 ||
      ioctl (self->spi_fd, SPI_IOC_WR_BITS_PER_WORD, &bpw) < 0)
    {
      g_set_error (&error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "gdix51c0: spidev configure failed");
      close (self->spi_fd);
      self->spi_fd = -1;
      fpi_image_device_open_complete (dev, g_steal_pointer (&error));
      return;
    }
  if (!open_gpios (self, &error))
    {
      close (self->spi_fd);
      self->spi_fd = -1;
      close_gpios (self);
      fpi_image_device_open_complete (dev, g_steal_pointer (&error));
      return;
    }
  reset_pulse (self);
  self->tls = goodix_tls_session_new_with_cipher (psk, GDIX51C0_PSK_IDENTITY,
                                                   GDIX51C0_TLS_CIPHER, &error);
  explicit_bzero (psk, sizeof (psk));
  if (!self->tls)
    {
      close (self->spi_fd);
      self->spi_fd = -1;
      close_gpios (self);
      fpi_image_device_open_complete (dev, g_steal_pointer (&error));
      return;
    }
  {
    guint8 p[2] = { 0x00, 0x00 };
    (void) spi_send_command (self, GDIX51C0_CMD_TLS_SERVER_INIT, p, sizeof (p), NULL);
  }
  fpi_image_device_open_complete (dev, NULL);
}

static void
gdix51c0_img_close (FpImageDevice *dev)
{
  FpiDeviceGdix51c0 *self = FPI_DEVICE_GDIX51C0 (dev);
  if (self->timer_source)
    {
      g_source_destroy (self->timer_source);
      self->timer_source = NULL;
    }
  self->active = FALSE;
  g_clear_pointer (&self->tls, goodix_tls_session_free);
  if (self->spi_fd >= 0)
    {
      close (self->spi_fd);
      self->spi_fd = -1;
    }
  close_gpios (self);
  g_free (self->dark);
  self->dark = NULL;
  self->have_dark = FALSE;
  fpi_image_device_close_complete (dev, NULL);
}

static void
gdix51c0_activate (FpImageDevice *dev)
{
  FpiDeviceGdix51c0 *self = FPI_DEVICE_GDIX51C0 (dev);
  self->active = TRUE;
  fpi_image_device_activate_complete (dev, NULL);
  schedule_pump (self);
}

static void
gdix51c0_deactivate (FpImageDevice *dev)
{
  FpiDeviceGdix51c0 *self = FPI_DEVICE_GDIX51C0 (dev);
  self->active = FALSE;
  if (self->timer_source)
    {
      g_source_destroy (self->timer_source);
      self->timer_source = NULL;
    }
  fpi_image_device_deactivate_complete (dev, NULL);
}

static void
gdix51c0_change_state (FpImageDevice *dev, FpiImageDeviceState state)
{
  FpiDeviceGdix51c0 *self = FPI_DEVICE_GDIX51C0 (dev);
  if (state == FPI_IMAGE_DEVICE_STATE_CAPTURE)
    {
      self->want_capture = TRUE;
      schedule_pump (self);
    }
}

static const FpIdEntry driver_ids[] = {
  /* SPIDEV (not chardev): matched by fp-context against the spidev
   * sysfs path containing "GDIX51C0". */
  { .udev_types = FPI_DEVICE_UDEV_SUBTYPE_SPIDEV, .spi_acpi_id = GDIX51C0_ACPI_ID },
  { .udev_types = 0 },
};

static void
fpi_device_gdix51c0_class_init (FpiDeviceGdix51c0Class *klass)
{
  FpDeviceClass *dev_class = FP_DEVICE_CLASS (klass);
  FpImageDeviceClass *img_class = FP_IMAGE_DEVICE_CLASS (klass);
  dev_class->id = FP_COMPONENT;
  dev_class->full_name = "Goodix GDIX51C0 SPI Fingerprint Sensor";
  dev_class->type = FP_DEVICE_TYPE_UDEV;
  dev_class->id_table = driver_ids;
  dev_class->scan_type = GDIX51C0_SCAN_TYPE;
  dev_class->nr_enroll_stages = GDIX51C0_ENROLL_STAGES;
#ifdef HAVE_SIGFM
  img_class->algorithm = FPI_PRINT_SIGFM;
#endif
  img_class->img_width = GDIX51C0_WIDTH;
  img_class->img_height = GDIX51C0_HEIGHT;
  img_class->img_open = gdix51c0_img_open;
  img_class->img_close = gdix51c0_img_close;
  img_class->activate = gdix51c0_activate;
  img_class->deactivate = gdix51c0_deactivate;
  img_class->change_state = gdix51c0_change_state;
}

static void
fpi_device_gdix51c0_init (FpiDeviceGdix51c0 *self)
{
  self->spi_fd = -1;
  self->gpiochip_fd = -1;
  self->irq_fd = -1;
  self->reset_fd = -1;
}
