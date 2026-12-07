// Goodix 27c6:581a (Xiaomi GM168) driver for libfprint

#include "drivers/goodixtls/goodix5xx.h"
#include "fp-device.h"
#include "fp-image-device.h"
#include "fp-image.h"
#include "fpi-assembling.h"
#include "fpi-context.h"
#include "fpi-image-device.h"
#include "fpi-image.h"
#include "fpi-ssm.h"
#include "glibconfig.h"
#include "gusb/gusb-device.h"
#include <stdio.h>
#include <stdlib.h>

#define FP_COMPONENT "goodixtls581a"

#include <glib.h>
#include <string.h>

#include "drivers_api.h"
#include "goodix.h"
#include "goodix_proto.h"
#include "goodix581a.h"

struct _FpiDeviceGoodixTls581a
{
  FpiDeviceGoodixTls5xx parent;

  GoodixTls5xxPix *calibration_img;
  FpiSsm *scan_ssm;
  guint activate_retries;
  guint spi_reset_retries;

  /* Set when the sensor's PSK digest does not match any known key. The
   * handshake is still attempted, but resetting the sensor cannot fix a key
   * mismatch, so the retry path is skipped.
   */
  gboolean psk_mismatch;
  gchar psk_digest[65];

  /* Sensor identity and calibration read during activation. Logged so a
   * report from a unit that fails at image acquisition distinguishes a
   * different sensor die or OTP layout from a protocol or timing problem.
   */
  guint32 chip_id;
  guint8 otp[64];
  gboolean otp_valid;

  /* Mutable per-device copies of the configuration table and command payloads
   * patched from OTP during activation.
   */
  guint8 mcu_config[sizeof (goodix_581a_config)];
  guint8 fdt_down[sizeof (goodix_581a_fdt_down)];
  guint8 fdt_up[sizeof (goodix_581a_fdt_up)];
  guint8 get_image_mode1[sizeof (goodix_581a_get_image_mode1)];
  guint8 get_image_mode5[sizeof (goodix_581a_get_image_mode5)];
  guint8 payload_36[sizeof (goodix_581a_payload_36)];
};

G_DECLARE_FINAL_TYPE (FpiDeviceGoodixTls581a, fpi_device_goodixtls581a, FPI,
                      DEVICE_GOODIXTLS581A, FpiDeviceGoodixTls5xx);

G_DEFINE_TYPE (FpiDeviceGoodixTls581a, fpi_device_goodixtls581a,
               FPI_TYPE_DEVICE_GOODIXTLS5XX);

enum activate_states {
  ACTIVATE_READ_AND_NOP,
  ACTIVATE_READ_FIRMWARE,
  ACTIVATE_CHECK_PSK,
  ACTIVATE_RESET,
  ACTIVATE_READ_REG,
  ACTIVATE_READ_OTP,
  ACTIVATE_CMD_D6,
  ACTIVATE_INIT_TLS,
  ACTIVATE_UPLOAD_MCU_CONFIG,
  ACTIVATE_CMD_C4_1,
  ACTIVATE_CMD_C4_2,
  ACTIVATE_CMD_D2,
  ACTIVATE_CMD_36,
  ACTIVATE_NUM_STATES,
};

enum scan_581a_states {
  SCAN_581A_CALIBRATE,
  SCAN_581A_ARM_TOUCH,
  SCAN_581A_CAPTURE,
  SCAN_581A_AWAIT_UP,
  SCAN_581A_NUM_STATES,
};

/* The 5xx decoder unpacks samples in stream order. The 581a sends 64 samples
 * for each of 80 columns, so transpose that stream into physical row-major
 * image order before baseline subtraction or image processing.
 */
static void
goodix_581a_decode_frame (GoodixTls5xxPix *frame, guint32 frame_size,
                          const guint8 *raw_frame, guint16 header_len,
                          guint16 footer_len)
{
  GoodixTls5xxPix stream[GOODIX_581A_FRAME_SIZE];

  goodixtls5xx_decode_frame (stream, frame_size, raw_frame, header_len,
                             footer_len);

  for (guint i = 0; i < GOODIX_581A_FRAME_SIZE; i++)
    frame[goodix_581a_stream_to_image_index (i)] = stream[i];
}

/* One scan action captures a Mode 1 ambient reference, waits for FDT touch,
 * captures Mode 5, then waits for finger-up. Keep the baseline across touches
 * in an enrollment action so samples share the same reference.
 */
static void
on_tls_init_ready (FpDevice *dev, gpointer user_data, GError *error)
{
  FpiSsm *ssm = user_data;
  if (error)
    {
      fp_err ("581a TLS handshake failed: %s", error->message);
      fpi_ssm_mark_failed (ssm, error);
      return;
    }
  fp_dbg ("581a TLS Handshake successfully established!");
  fpi_ssm_next_state (ssm);
}

/* GM168SEC exposes SHA256(PSK) under preset-PSK tag 0xbb020001. A digest
 * cannot be turned back into the key, so the driver compares it against the
 * keys it knows and hands the matching one to OpenSSL. Factory units are
 * provisioned with a random per-device key, so an unknown digest has to be
 * re-keyed with the provisioning tool; it cannot be derived here.
 */
#define GOODIX_581A_PSK_TAG 0xbb020001

typedef struct
{
  const gchar  *name;
  const guint8 *key;
  guint16       length;
} Goodix581aPskCandidate;

static const guint8 goodix_581a_psk_zeros[32] = { 0 };

/* Classic Goodix 5xx key: 16 zero bytes followed by the a0..0a pattern. */
static const guint8 goodix_581a_psk_5xx[32] = {
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0xa0, 0xb0, 0xc0, 0xd0, 0xe0, 0xf0, 0x01, 0x02,
  0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a,
};

/* Erased flash, seen on parts that were never provisioned. */
static const guint8 goodix_581a_psk_erased[32] = {
  0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
  0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
  0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
  0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
};

static const Goodix581aPskCandidate goodix_581a_psk_candidates[] = {
  { "all-zero", goodix_581a_psk_zeros, sizeof (goodix_581a_psk_zeros) },
  { "Goodix 5xx", goodix_581a_psk_5xx, sizeof (goodix_581a_psk_5xx) },
  { "erased-flash", goodix_581a_psk_erased, sizeof (goodix_581a_psk_erased) },
};

static void
on_581a_firmware_version (FpDevice *dev, gchar *firmware,
                          gpointer user_data, GError *error)
{
  FpiSsm *ssm = user_data;

  if (error)
    {
      fp_warn ("581a: firmware version query failed: %s", error->message);
      g_clear_error (&error);
      fpi_ssm_next_state (ssm);
      return;
    }

  fp_dbg ("581a firmware version: %s", firmware ? firmware : "(empty)");
  fpi_ssm_next_state (ssm);
}

static void
goodix_581a_reset_payloads (FpiDeviceGoodixTls581a *self)
{
  memcpy (self->mcu_config, goodix_581a_config, sizeof (self->mcu_config));
  memcpy (self->fdt_down, goodix_581a_fdt_down, sizeof (self->fdt_down));
  memcpy (self->fdt_up, goodix_581a_fdt_up, sizeof (self->fdt_up));
  memcpy (self->get_image_mode1, goodix_581a_get_image_mode1,
          sizeof (self->get_image_mode1));
  memcpy (self->get_image_mode5, goodix_581a_get_image_mode5,
          sizeof (self->get_image_mode5));
  memcpy (self->payload_36, goodix_581a_payload_36, sizeof (self->payload_36));
}

/* 0xa2 toggles the sensor reset pin and returns a 3-byte status header
 * ([status, irq_lo, irq_hi]). Wait 15 ms before probing SPI register 0x0000
 * so the sensor die finishes waking up (matching Windows Sleep(10)).
 */
static void
on_581a_reset_reply (FpDevice *dev, guint8 *data, guint16 length,
                     gpointer user_data, GError *error)
{
  FpiSsm *ssm = user_data;

  if (error)
    {
      fpi_ssm_mark_failed (ssm, error);
      return;
    }

  if (data && length > 0)
    {
      g_autofree gchar *reply = data_to_str (data, length);
      fp_warn ("581a: reset reply (%u bytes): %s", length, reply);
    }
  else
    {
      fp_warn ("581a: reset reply was empty");
    }

  fpi_ssm_next_state_delayed (ssm, 15);
}

/* 0x82 returns the sensor die ID (four bytes, e.g. 0f a6 00 22 for a
 * GF3258 DN2). When the sensor die does not respond over SPI it returns
 * 00 00 00 00, which causes subsequent 0x20 image captures to hang waiting
 * for a sensor interrupt; retry reset once before failing activation.
 */
static void
on_581a_chip_id (FpDevice *dev, guint8 *data, guint16 length,
                 gpointer user_data, GError *error)
{
  FpiSsm *ssm = user_data;
  FpiDeviceGoodixTls581a *self = FPI_DEVICE_GOODIXTLS581A (dev);

  if (error)
    {
      fp_warn ("581a: chip ID read failed: %s", error->message);
      fpi_ssm_mark_failed (ssm, error);
      return;
    }

  if (data && length >= 4)
    {
      self->chip_id = ((guint32) data[0] << 24) | ((guint32) data[1] << 16) |
                      ((guint32) data[2] << 8) | data[3];
      fp_warn ("581a: sensor chip ID %02x %02x %02x %02x",
               data[0], data[1], data[2], data[3]);
    }
  else
    {
      self->chip_id = 0;
      fp_warn ("581a: chip ID reply has unexpected length %u", length);
    }

  if (self->chip_id == 0)
    {
      if (self->spi_reset_retries < 1)
        {
          self->spi_reset_retries++;
          fp_warn ("581a: sensor die did not answer SPI (chip ID 00 00 00 00); "
                   "retrying sensor reset");
          fpi_ssm_jump_to_state_delayed (ssm, ACTIVATE_RESET, 20);
          return;
        }

      fpi_ssm_mark_failed (ssm,
                           g_error_new (G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                                        "581a: sensor die did not answer SPI "
                                        "after reset (chip ID 00 00 00 00)"));
      return;
    }

  fpi_ssm_next_state (ssm);
}

static gboolean
goodix_581a_bytes_nonzero (const guint8 *data, gsize len)
{
  for (gsize i = 0; i < len; i++)
    {
      if (data[i] == 0)
        return FALSE;
    }

  return TRUE;
}

static const gchar *
goodix_581a_dac_source_str (Goodix581aOtpDacSource src)
{
  switch (src)
    {
    case GOODIX_581A_OTP_DAC_FT:
      return "FT";
    case GOODIX_581A_OTP_DAC_MT:
      return "MT";
    case GOODIX_581A_OTP_DAC_FALLBACK:
      return "fallback";
    case GOODIX_581A_OTP_DAC_NONE:
    default:
      return "none";
    }
}

/* Goodix OTP CRC-8: polynomial 0x07, non-reflected, initial 0x00, inverted
 * final remainder (matches Wbdi.dll 0x1800c50e0 / table at 0x1801fcad0).
 */
guint8
goodix_581a_otp_crc8 (const guint8 *data, gsize length)
{
  guint8 crc = 0;

  for (gsize i = 0; i < length; i++)
    {
      crc ^= data[i];
      for (int bit = 0; bit < 8; bit++)
        crc = (crc & 0x80) ? ((guint8) ((crc << 1) ^ 0x07)) : ((guint8) (crc << 1));
    }

  return (guint8) (~crc);
}

/* Validate and decode the 64-byte GM168 OTP following Wbdi.dll
 * (milan_hu_series_update_dac_register_from_otp / _MilanHUSerGetTcodeAndDiffFromOtp
 * / _MilanFSerGetFdtOffsetFromOtp).
 */
void
goodix_581a_decode_otp (const guint8 otp[64], Goodix581aOtpCalib *calib)
{
  guint8 ft_info[23];
  guint8 mt_info[23];
  gsize pos = 0;

  memset (calib, 0, sizeof (*calib));

  /* FT_INFO CRC: otp[0x0b..0x15] || otp[0x1c] || otp[0x32..0x3b] || otp[0x3e] -> otp[0x3d] */
  memcpy (ft_info + pos, otp + 0x0b, 11);
  pos += 11;
  ft_info[pos++] = otp[0x1c];
  memcpy (ft_info + pos, otp + 0x32, 10);
  pos += 10;
  ft_info[pos++] = otp[0x3e];
  calib->ft_info_valid =
    goodix_581a_bytes_nonzero (otp + 0x32, 4) &&
    goodix_581a_otp_crc8 (ft_info, pos) == otp[0x3d];

  calib->ft_dac_valid =
    goodix_581a_bytes_nonzero (otp + 0x32, 4) &&
    goodix_581a_otp_crc8 (otp + 0x32, 4) == otp[0x3e];

  /* MT_INFO CRC: otp[0x16..0x1b] || otp[0x1d..0x23] || otp[0x28..0x31] -> otp[0x3f] */
  pos = 0;
  memcpy (mt_info + pos, otp + 0x16, 6);
  pos += 6;
  memcpy (mt_info + pos, otp + 0x1d, 7);
  pos += 7;
  memcpy (mt_info + pos, otp + 0x28, 10);
  pos += 10;
  calib->mt_info_valid =
    goodix_581a_bytes_nonzero (otp + 0x2e, 4) &&
    goodix_581a_otp_crc8 (mt_info, pos) == otp[0x3f];

  calib->mt_dac_valid =
    goodix_581a_bytes_nonzero (otp + 0x2e, 4) &&
    goodix_581a_otp_crc8 (otp + 0x2e, 4) == otp[0x16];

  if (calib->ft_info_valid || calib->ft_dac_valid)
    {
      calib->dac_source = GOODIX_581A_OTP_DAC_FT;
      memcpy (calib->dac, otp + 0x32, 4);
    }
  else if (calib->mt_info_valid || calib->mt_dac_valid)
    {
      calib->dac_source = GOODIX_581A_OTP_DAC_MT;
      memcpy (calib->dac, otp + 0x2e, 4);
    }
  else
    {
      guint8 matches = 0;

      for (int i = 0; i < 4; i++)
        {
          if (otp[0x2e + i] != 0 && otp[0x2e + i] == otp[0x32 + i])
            matches++;
        }

      if (matches == 4)
        {
          calib->dac_source = GOODIX_581A_OTP_DAC_FALLBACK;
          memcpy (calib->dac, otp + 0x32, 4);
        }
      else if (matches == 3)
        {
          gboolean all_nonzero = TRUE;

          for (int i = 0; i < 4; i++)
            {
              if (otp[0x2e + i] == otp[0x32 + i])
                {
                  calib->dac[i] = otp[0x2e + i];
                }
              else
                {
                  guint sum = (guint) otp[0x2e + ((i + 1) & 3)] +
                              (guint) otp[0x2e + ((i + 2) & 3)] +
                              (guint) otp[0x2e + ((i + 3) & 3)];
                  calib->dac[i] = (guint8) (sum / 3);
                }

              if (calib->dac[i] == 0)
                all_nonzero = FALSE;
            }

          if (all_nonzero)
            calib->dac_source = GOODIX_581A_OTP_DAC_FALLBACK;
          else
            memset (calib->dac, 0, sizeof (calib->dac));
        }
    }

  /* Tcode / diff byte at otp[0x2a..0x2d] (covered by MT_INFO when only MT ran). */
  {
    guint8 raw = 0;

    if (otp[0x2a] != 0 && otp[0x2a] == (guint8) (~otp[0x2b]))
      raw = otp[0x2a];
    else if (otp[0x2d] != 0 && otp[0x2d] == (guint8) (~otp[0x2b]))
      raw = otp[0x2d];
    else if (otp[0x2a] != 0 && otp[0x2d] == otp[0x2a])
      raw = otp[0x2a];

    if (raw != 0)
      {
        guint32 tcode = (((guint32) (raw >> 4) & 0x0f) + 1u) << 4;
        guint32 diff = ((((((guint32) (raw & 0x0f) + 2u) * 100u * 0x100u) / tcode) / 3u) >> 4) & 0xffu;

        calib->has_tcode_diff = TRUE;
        calib->tcode = (guint16) tcode;
        calib->diff = (guint16) diff;
      }
  }

  /* 2-of-3 vote for FDT offset in otp[0x1b] (bits[1:0], bits[5:4], ~bits[3:2]). */
  {
    guint8 v = otp[0x1b];
    guint8 a = v & 0x03;
    guint8 b = (v >> 4) & 0x03;
    guint8 c = ((guint8) (~v) >> 2) & 0x03;

    if (a == b || a == c)
      {
        calib->has_fdt_offset = TRUE;
        calib->fdt_offset = a;
      }
    else if (b == c)
      {
        calib->has_fdt_offset = TRUE;
        calib->fdt_offset = b;
      }
  }
}

static void
patch_dac_le16_array (guint8 *buf, gsize buf_len, gsize offset,
                      const guint8 dac[4])
{
  if (!buf || offset + 8 > buf_len)
    return;

  for (gsize i = 0; i < 4; i++)
    {
      buf[offset + i * 2] = dac[i];
      buf[offset + i * 2 + 1] = 0x00;
    }
}

static void
patch_config_reg_mode (guint8 *cfg, gsize cfg_len, guint8 start_off,
                       guint8 len, guint16 target_reg, guint16 val,
                       gboolean preserve_high_byte)
{
  gsize end_off;

  if (!cfg || cfg_len < 256)
    return;

  end_off = (gsize) start_off + (gsize) len;
  if (end_off > cfg_len - 2)
    return;

  for (gsize off = start_off; off + 4 <= end_off; off += 4)
    {
      guint16 reg = (guint16) cfg[off] | ((guint16) cfg[off + 1] << 8);

      if (reg == target_reg)
        {
          guint16 next_val = val;

          if (preserve_high_byte)
            {
              guint16 cur = (guint16) cfg[off + 2] | ((guint16) cfg[off + 3] << 8);
              next_val = (cur & 0xff00u) | (val & 0x00ffu);
            }

          cfg[off + 2] = (guint8) (next_val & 0xffu);
          cfg[off + 3] = (guint8) ((next_val >> 8) & 0xffu);
          return;
        }
    }
}

static void
update_config_checksum (guint8 *cfg, gsize cfg_len)
{
  guint32 sum = 0xa5a5u;
  guint16 csum;

  if (!cfg || cfg_len < 256)
    return;

  for (gsize off = 0; off < 254; off += 2)
    sum += (guint32) cfg[off] | ((guint32) cfg[off + 1] << 8);

  csum = (guint16) (0u - sum);
  cfg[254] = (guint8) (csum & 0xffu);
  cfg[255] = (guint8) ((csum >> 8) & 0xffu);
}

void
goodix_581a_apply_otp_to_payloads (const Goodix581aOtpCalib *calib,
                                   guint8                   *mcu_config,
                                   gsize                     mcu_config_len,
                                   guint8                   *fdt_down,
                                   gsize                     fdt_down_len,
                                   guint8                   *fdt_up,
                                   gsize                     fdt_up_len,
                                   guint8                   *get_image_mode1,
                                   gsize                     get_image_mode1_len,
                                   guint8                   *get_image_mode5,
                                   gsize                     get_image_mode5_len,
                                   guint8                   *payload_36,
                                   gsize                     payload_36_len)
{
  g_return_if_fail (calib != NULL);

  if (calib->dac_source != GOODIX_581A_OTP_DAC_NONE)
    {
      patch_dac_le16_array (fdt_down, fdt_down_len, 2, calib->dac);
      patch_dac_le16_array (fdt_down, fdt_down_len, 26, calib->dac);
      patch_dac_le16_array (fdt_up, fdt_up_len, 2, calib->dac);
      patch_dac_le16_array (get_image_mode1, get_image_mode1_len, 2, calib->dac);
      patch_dac_le16_array (get_image_mode5, get_image_mode5_len, 2, calib->dac);
      patch_dac_le16_array (payload_36, payload_36_len, 2, calib->dac);
    }

  if (mcu_config && mcu_config_len >= 256)
    {
      if (calib->has_tcode_diff)
        {
          if (calib->tcode > 0)
            patch_config_reg_mode (mcu_config, mcu_config_len,
                                   mcu_config[9], mcu_config[10],
                                   0x005cu, calib->tcode, FALSE);
          if (calib->diff > 0)
            patch_config_reg_mode (mcu_config, mcu_config_len,
                                   mcu_config[5], mcu_config[6],
                                   0x0082u, (guint16) ((calib->diff << 8) | 0x0080u),
                                   FALSE);
        }

      if (calib->has_fdt_offset && calib->fdt_offset > 0)
        patch_config_reg_mode (mcu_config, mcu_config_len,
                               mcu_config[5], mcu_config[6],
                               0x0056u, (guint16) (calib->fdt_offset + 4u),
                               TRUE);

      update_config_checksum (mcu_config, mcu_config_len);
    }
}

/* 0xa6 returns the 64-byte sensor OTP. It holds the per-unit calibration
 * (tcode, diff, FDT offset, DAC pairs) that Windows patches into the 0x90
 * config and image payloads.
 */
static void
on_581a_otp (FpDevice *dev, guint8 *data, guint16 length,
             gpointer user_data, GError *error)
{
  FpiSsm *ssm = user_data;
  FpiDeviceGoodixTls581a *self = FPI_DEVICE_GOODIXTLS581A (dev);

  if (error)
    {
      fp_warn ("581a: OTP read failed: %s", error->message);
      g_clear_error (&error);
      fpi_ssm_next_state (ssm);
      return;
    }

  if (data && length == sizeof (self->otp))
    {
      Goodix581aOtpCalib calib;

      memcpy (self->otp, data, sizeof (self->otp));
      self->otp_valid = TRUE;
      g_autofree gchar *otp = data_to_str (data, length);
      fp_warn ("581a: sensor OTP %s", otp);

      goodix_581a_decode_otp (self->otp, &calib);
      goodix_581a_apply_otp_to_payloads (&calib,
                                         self->mcu_config, sizeof (self->mcu_config),
                                         self->fdt_down, sizeof (self->fdt_down),
                                         self->fdt_up, sizeof (self->fdt_up),
                                         self->get_image_mode1, sizeof (self->get_image_mode1),
                                         self->get_image_mode5, sizeof (self->get_image_mode5),
                                         self->payload_36, sizeof (self->payload_36));

      if (calib.dac_source != GOODIX_581A_OTP_DAC_NONE || calib.has_tcode_diff)
        fp_warn ("581a: OTP calibration applied: dac_src=%s dacs=%02x %02x %02x %02x "
                 "tcode=%s0x%03x diff=0x%02x fdt_offset=%s%u "
                 "(crc ft=%d/%d mt=%d/%d, cfg_csum=%02x%02x)",
                 goodix_581a_dac_source_str (calib.dac_source),
                 calib.dac[0], calib.dac[1], calib.dac[2], calib.dac[3],
                 calib.has_tcode_diff ? "" : "default/", calib.tcode, calib.diff,
                 calib.has_fdt_offset ? "" : "none/", calib.fdt_offset,
                 calib.ft_info_valid, calib.ft_dac_valid,
                 calib.mt_info_valid, calib.mt_dac_valid,
                 self->mcu_config[254], self->mcu_config[255]);
      else
        fp_warn ("581a: OTP contains no valid calibration (crc ft=%d/%d mt=%d/%d); "
                 "using default config and DACs",
                 calib.ft_info_valid, calib.ft_dac_valid,
                 calib.mt_info_valid, calib.mt_dac_valid);
    }
  else
    {
      fp_warn ("581a: OTP reply has unexpected length %u (expected %zu)",
               length, sizeof (self->otp));
    }

  fpi_ssm_next_state (ssm);
}

/* Log the reply payload of a command, then continue. Used for 0x36, whose
 * 16-byte reply Windows reads before requesting the first image.
 */
static void
on_581a_cmd_reply (FpDevice *dev, guint8 *data, guint16 length,
                   gpointer user_data, GError *error)
{
  FpiSsm *ssm = user_data;

  if (error)
    {
      fp_warn ("581a: command reply failed: %s", error->message);
      g_clear_error (&error);
      fpi_ssm_next_state (ssm);
      return;
    }

  if (data && length > 0)
    {
      g_autofree gchar *reply = data_to_str (data, length);
      fp_warn ("581a: command reply (%u bytes): %s", length, reply);
    }

  fpi_ssm_next_state (ssm);
}

static void
on_581a_psk_read (FpDevice *dev, gboolean success, guint32 flags,
                  guint8 *psk, guint16 length, gpointer user_data,
                  GError *error)
{
  FpiSsm *ssm = user_data;
  FpiDeviceGoodixTls581a *self = FPI_DEVICE_GOODIXTLS581A (dev);

  if (error)
    {
      /* Some firmware rejects the read in application mode. The TLS
       * handshake is the authoritative check, so keep going.
       */
      fp_warn ("581a: preset PSK read failed: %s", error->message);
      g_clear_error (&error);
      fpi_ssm_next_state (ssm);
      return;
    }

  if (success && flags == GOODIX_581A_PSK_TAG &&
      length == sizeof (goodix_581a_psk_zeros) && psk)
    {
      g_autofree gchar *digest = data_to_str (psk, length);
      const Goodix581aPskCandidate *match = NULL;

      for (guint i = 0; i < G_N_ELEMENTS (goodix_581a_psk_candidates); i++)
        {
          const Goodix581aPskCandidate *candidate =
            &goodix_581a_psk_candidates[i];
          g_autofree gchar *candidate_digest =
            g_compute_checksum_for_data (G_CHECKSUM_SHA256,
                                         candidate->key,
                                         candidate->length);

          if (g_strcmp0 (digest, candidate_digest) == 0)
            {
              match = candidate;
              break;
            }
        }

      if (match)
        {
          goodix_set_tls_psk (dev, match->key, match->length);
          self->psk_mismatch = FALSE;
          self->psk_digest[0] = '\0';
          fp_warn ("581a: sensor PSK matches the %s key; using it for TLS",
                   match->name);
        }
      else
        {
          self->psk_mismatch = TRUE;
          g_strlcpy (self->psk_digest, digest, sizeof (self->psk_digest));
          fp_warn ("581a: sensor PSK digest %s is not a known key; the sensor "
                   "holds a random per-device PSK. Re-key it with the "
                   "provisioning tool from the goodix-fingerprint-drivers "
                   "repository (or extract the Windows-provisioned key); "
                   "trying the default key anyway", digest);
        }
    }
  else
    {
      fp_dbg ("581a: preset PSK not readable (success=%d, flags=0x%08x)",
              success, flags);
    }

  fpi_ssm_next_state (ssm);
}

static void
activate_run_state (FpiSsm *ssm, FpDevice *dev)
{
  FpiDeviceGoodixTls581a *self = FPI_DEVICE_GOODIXTLS581A (dev);
  static const guint8 reset_payload[] = {0x05, 0x14};
  static const guint8 reg_payload[] = {0x00, 0x00, 0x00, 0x04, 0x00};
  static const guint8 otp_payload[] = {0x40, 0x00};
  static const guint8 d6_payload[] = {0x00, 0x00};
  static const guint8 c4_payload[] = {0x01, 0x00};
  static const guint8 d2_payload[] = {0x00, 0x00};

  /* Firmware requires this command order; TLS must be established before
   * uploading the sensor-specific MCU configuration.
   */
  switch (fpi_ssm_get_cur_state (ssm))
    {
    case ACTIVATE_READ_AND_NOP:
      goodix_start_read_loop (dev);
      goodix_send_nop (dev, goodixtls5xx_check_none, ssm);
      break;

    case ACTIVATE_READ_FIRMWARE:
      goodix_send_query_firmware_version (dev, on_581a_firmware_version, ssm);
      break;

    case ACTIVATE_CHECK_PSK:
      /* Besides selecting the key, this read resets the sensor's TLS key
       * state. Skipping it leaves a unit that was powered on after a failed
       * session rejecting every handshake until it is power-cycled.
       */
      goodix_send_gm168_preset_psk_read (dev, GOODIX_581A_PSK_TAG,
                                         sizeof (goodix_581a_psk_zeros),
                                         on_581a_psk_read, ssm);
      break;

    case ACTIVATE_RESET:
      goodix_send_protocol (dev, GOODIX_CMD_RESET, reset_payload, sizeof (reset_payload),
                            NULL, TRUE, 500, TRUE, on_581a_reset_reply, ssm);
      break;

    case ACTIVATE_READ_REG:
      goodix_send_protocol (dev, GOODIX_CMD_READ_SENSOR_REGISTER, reg_payload, sizeof (reg_payload),
                            NULL, TRUE, 500, TRUE, on_581a_chip_id, ssm);
      break;

    case ACTIVATE_READ_OTP:
      goodix_send_protocol (dev, GOODIX_CMD_READ_OTP, otp_payload, sizeof (otp_payload),
                            NULL, TRUE, 500, TRUE, on_581a_otp, ssm);
      break;

    case ACTIVATE_CMD_D6:
      goodix_send_protocol (dev, 0xd6, d6_payload, sizeof (d6_payload),
                            NULL, TRUE, 500, TRUE, goodixtls5xx_check_none_cmd, ssm);
      break;

    case ACTIVATE_INIT_TLS:
      goodix_tls_init (dev, on_tls_init_ready, ssm);
      break;

    case ACTIVATE_UPLOAD_MCU_CONFIG:
      goodix_send_upload_config_mcu (dev, self->mcu_config,
                                     sizeof (self->mcu_config), NULL,
                                     goodixtls5xx_check_config_upload, ssm);
      break;

    case ACTIVATE_CMD_C4_1:
      goodix_send_protocol (dev, 0xc4, c4_payload, sizeof (c4_payload),
                            NULL, TRUE, 500, FALSE, goodixtls5xx_check_none_cmd, ssm);
      break;

    case ACTIVATE_CMD_C4_2:
      goodix_send_protocol (dev, 0xc4, c4_payload, sizeof (c4_payload),
                            NULL, TRUE, 500, FALSE, goodixtls5xx_check_none_cmd, ssm);
      break;

    case ACTIVATE_CMD_D2:
      goodix_send_protocol (dev, 0xd2, d2_payload, sizeof (d2_payload),
                            NULL, TRUE, 500, TRUE, goodixtls5xx_check_none_cmd, ssm);
      break;

    case ACTIVATE_CMD_36:
      goodix_send_protocol (dev, GOODIX_CMD_MCU_SWITCH_TO_FDT_MODE,
                            self->payload_36, sizeof (self->payload_36),
                            NULL, TRUE, 500, TRUE, on_581a_cmd_reply, ssm);
      break;
    }
}

static void
activate_complete (FpiSsm *ssm, FpDevice *dev, GError *error)
{
  FpiDeviceGoodixTls581a *self = FPI_DEVICE_GOODIXTLS581A (dev);

  if (!error)
    {
      self->activate_retries = 0;
      if (self->psk_mismatch)
        {
          fp_warn ("581a: handshake succeeded although the PSK digest %s is "
                   "not a known key; the digest does not identify the TLS key",
                   self->psk_digest);
          self->psk_mismatch = FALSE;
          self->psk_digest[0] = '\0';
        }
      fp_dbg ("581a activation successfully completed!");
      fpi_image_device_activate_complete (FP_IMAGE_DEVICE (dev), NULL);
      return;
    }

  fp_err ("581a failed during activation: %s (code: %d)", error->message,
          error->code);

  /* A key mismatch is persistent: the sensor stores a PSK that does not
   * match any key the driver knows, so neither the protocol reset nor a USB
   * port reset can make the handshake succeed. Report the digest instead of
   * retrying and telling the user to power-cycle.
   */
  if (self->psk_mismatch)
    {
      GError *psk_error =
        g_error_new (G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                     "581a: the sensor's PSK is not a known key "
                     "(SHA256(PSK)=%s). Factory units use a random per-device "
                     "key, so re-key the sensor with tools/provision_psk_581a.py "
                     "from the goodix-fingerprint-drivers repository, or "
                     "extract the Windows-provisioned key. Resetting the sensor "
                     "cannot help (%s)",
                     self->psk_digest, error->message);

      self->activate_retries = 0;
      g_clear_error (&error);
      fpi_image_device_activate_complete (FP_IMAGE_DEVICE (dev), psk_error);
      return;
    }

  /* A rejected TLS handshake or unresponsive SPI die can leave the sensor
   * wedged until a USB port reset clears it. Retry once: activation starts
   * with a NOP and a reset command, which recovers a transient failure and
   * only costs one extra attempt when the sensor stays wedged.
   */
  if (self->activate_retries < 1)
    {
      GError *cleanup_error = NULL;
      gboolean spi_unresponsive = (self->chip_id == 0);

      self->activate_retries++;
      self->spi_reset_retries = 0;
      self->chip_id = 0;
      self->otp_valid = FALSE;
      goodix_581a_reset_payloads (self);
      g_clear_error (&error);
      fp_warn ("581a: restarting activation after %s",
               spi_unresponsive ? "unresponsive sensor SPI" : "a failed TLS setup");

      goodix_shutdown_tls (dev, &cleanup_error);
      g_clear_error (&cleanup_error);
      goodix_reset_state (dev);

      /* A rejected handshake or stuck sensor die can leave the sensor in a
       * state that ignores the protocol reset command, but a USB port reset
       * clears it. Recovery may still take a few seconds, so a second failure
       * is reported to the user.
       */
      if (goodix_usb_reset (dev, &cleanup_error))
        {
          fp_warn ("581a: reset the sensor after the failed activation");
        }
      else
        {
          fp_warn ("581a: could not reset the sensor: %s",
                   cleanup_error->message);
          g_clear_error (&cleanup_error);
        }

      fpi_ssm_start (fpi_ssm_new (dev, activate_run_state, ACTIVATE_NUM_STATES),
                     activate_complete);
      return;
    }

  if (self->chip_id == 0)
    fp_warn ("581a: the sensor die remains unresponsive over SPI (chip ID "
             "00 00 00 00); power-cycle the machine or check hardware if this "
             "persists");
  else
    fp_warn ("581a: the sensor keeps rejecting the TLS handshake; power-cycle "
             "the machine if this persists");
  self->activate_retries = 0;
  fpi_image_device_activate_complete (FP_IMAGE_DEVICE (dev), error);
}

static void
dev_activate (FpImageDevice *img_dev)
{
  FpDevice *dev = FP_DEVICE (img_dev);
  FpiDeviceGoodixTls581a *self = FPI_DEVICE_GOODIXTLS581A (dev);

  self->activate_retries = 0;
  self->spi_reset_retries = 0;
  self->psk_mismatch = FALSE;
  self->psk_digest[0] = '\0';
  self->chip_id = 0;
  self->otp_valid = FALSE;
  goodix_581a_reset_payloads (self);
  fpi_ssm_start (fpi_ssm_new (dev, activate_run_state, ACTIVATE_NUM_STATES),
                 activate_complete);
}

static void
on_581a_calib_read (FpDevice *dev, guint8 *data, guint16 length,
                    gpointer user_data, GError *error)
{
  FpiSsm *ssm = user_data;
  FpiDeviceGoodixTls581a *self = FPI_DEVICE_GOODIXTLS581A (dev);

  if (!self->scan_ssm || self->scan_ssm != ssm)
    {
      if (error)
        g_error_free (error);
      return;
    }

  if (error)
    {
      fp_err ("581a: Failed to capture baseline image: %s", error->message);
      fpi_ssm_mark_failed (ssm, error);
      return;
    }

  if (!data || length != GOODIX_581A_RAW_FRAME_SIZE)
    {
      fpi_ssm_mark_failed (ssm,
                           g_error_new (G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                                        "581a baseline frame has invalid length %u (expected %u)",
                                        length, GOODIX_581A_RAW_FRAME_SIZE));
      return;
    }

  g_clear_pointer (&self->calibration_img, g_free);
  self->calibration_img = g_malloc0 (GOODIX_581A_FRAME_SIZE * sizeof (GoodixTls5xxPix));
  /* Save the untouched-pad frame as the reference for subsequent Mode 5
   * captures. The image callback subtracts this baseline before filtering.
   */
  goodix_581a_decode_frame (self->calibration_img, length, data, 0, 4);

  fp_dbg ("581a: Ambient baseline acquired successfully!");
  fpi_ssm_next_state (ssm);
}

static void
on_581a_touch_detected (FpDevice *dev, guint8 *data, guint16 length,
                        gpointer user_data, GError *error)
{
  FpiSsm *ssm = user_data;
  FpiDeviceGoodixTls581a *self = FPI_DEVICE_GOODIXTLS581A (dev);

  if (!self->scan_ssm || self->scan_ssm != ssm)
    {
      if (error)
        g_error_free (error);
      return;
    }

  if (error)
    {
      fp_err ("581a: Touch interrupt error: %s", error->message);
      fpi_ssm_mark_failed (ssm, error);
      return;
    }

  fp_dbg ("581a: Hardware capacitive touch detected on sensor!");
  fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (dev), TRUE);
  fpi_ssm_next_state (ssm);
}

static int
compare_ints (const void *a, const void *b)
{
  int arg1 = *(const int *) a;
  int arg2 = *(const int *) b;
  return (arg1 > arg2) - (arg1 < arg2);
}

/* Optional diagnostic capture. Set GOODIX_581A_DUMP_DIR to a writable
 * directory to save the exact 8-bit image that SIGFM receives. This is off by
 * default and does not change the capture or matching path.
 */
static void
goodix_581a_dump_frame (const guint8 *data)
{
  const gchar *dir = g_getenv ("GOODIX_581A_DUMP_DIR");
  static guint counter = 0;

  if (dir == NULL || *dir == '\0')
    return;

  g_autofree gchar *name = g_strdup_printf ("581a-%" G_GINT64_FORMAT "-%03u.pgm",
                                            g_get_real_time (), counter++);
  g_autofree gchar *path = g_build_filename (dir, name, NULL);
  g_autofree gchar *header = g_strdup_printf ("P5\n%d %d\n255\n",
                                              GOODIX_581A_WIDTH,
                                              GOODIX_581A_HEIGHT);
  const gsize header_len = strlen (header);
  const gsize image_len = GOODIX_581A_FRAME_SIZE;
  g_autofree guint8 *pgm = g_malloc (header_len + image_len);

  memcpy (pgm, header, header_len);
  memcpy (pgm + header_len, data, image_len);

  if (g_file_set_contents (path, (const gchar *) pgm,
                           (gssize) (header_len + image_len), NULL))
    fp_dbg ("581a: saved diagnostic frame %s", path);
  else
    fp_warn ("581a: failed to save diagnostic frame %s", path);
}

static void
on_581a_mode5_read (FpDevice *dev, guint8 *data, guint16 length,
                    gpointer user_data, GError *error)
{
  FpiSsm *ssm = user_data;
  FpiDeviceGoodixTls581a *self = FPI_DEVICE_GOODIXTLS581A (dev);

  if (!self->scan_ssm || self->scan_ssm != ssm)
    {
      if (error)
        g_error_free (error);
      return;
    }

  if (error)
    {
      fp_err ("581a: Failed to capture Mode 5 scan: %s", error->message);
      fpi_ssm_mark_failed (ssm, error);
      return;
    }

  if (!data || length != GOODIX_581A_RAW_FRAME_SIZE)
    {
      fpi_ssm_mark_failed (ssm,
                           g_error_new (G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                                        "581a scan frame has invalid length %u (expected %u)",
                                        length, GOODIX_581A_RAW_FRAME_SIZE));
      return;
    }

  GoodixTls5xxPix raw_frame[GOODIX_581A_FRAME_SIZE];
  goodix_581a_decode_frame (raw_frame, length, data, 0, 4);

  /* Subtract the ambient baseline directly, exactly like the verified
   * userspace capture. A fitted gain/offset can absorb part of the finger's
   * capacitive modulation, so it is only computed below for diagnostics.
   */
  double sum_baseline = 0.0;
  double sum_scan = 0.0;
  double sum_baseline_sq = 0.0;
  double sum_baseline_scan = 0.0;
  guint n_fit = 0;
  for (guint i = 0; i < GOODIX_581A_FRAME_SIZE; i++)
    {
      const double baseline = self->calibration_img ? self->calibration_img[i] : 0;
      const double scan = raw_frame[i];

      if (baseline == 0.0 && scan == 0.0)
        continue;

      sum_baseline += baseline;
      sum_scan += scan;
      sum_baseline_sq += baseline * baseline;
      sum_baseline_scan += baseline * scan;
      n_fit++;
    }

  double gain = 1.0;
  double offset = 0.0;
  if (n_fit > 0)
    {
      const double denominator = n_fit * sum_baseline_sq - sum_baseline * sum_baseline;
      if (denominator > 0.0)
        gain = (n_fit * sum_baseline_scan - sum_baseline * sum_scan) / denominator;
      offset = (sum_scan - gain * sum_baseline) / n_fit;
    }

  gint32 residual[GOODIX_581A_FRAME_SIZE];
  for (int y = 0; y < GOODIX_581A_HEIGHT; y++)
    {
      for (int x = 0; x < GOODIX_581A_WIDTH; x++)
        {
          int idx = y * GOODIX_581A_WIDTH + x;
          const gint32 baseline = self->calibration_img ? self->calibration_img[idx] : 0;
          residual[idx] = raw_frame[idx] - baseline;
        }
    }

  /* The baseline-subtracted residual still contains slow baseline drift and
   * the sensor's illumination gradient. High-pass it with a 3x3 box filter so
   * that ridge detail, not drift, sets the normalization range. This mirrors
   * the known-good userspace capture that produced visible dermal ridges.
   */
  gint32 highpass[GOODIX_581A_FRAME_SIZE];
  gint32 active_vals[GOODIX_581A_FRAME_SIZE];
  gint32 residual_vals[GOODIX_581A_FRAME_SIZE];
  int n_active = 0;
  int n_residual = 0;

  for (int y = 0; y < GOODIX_581A_HEIGHT; y++)
    {
      for (int x = 0; x < GOODIX_581A_WIDTH; x++)
        {
          gint32 blur_sum = 0;
          for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++)
              {
                const int sy = CLAMP (y + dy, 0, GOODIX_581A_HEIGHT - 1);
                const int sx = CLAMP (x + dx, 0, GOODIX_581A_WIDTH - 1);
                blur_sum += residual[sy * GOODIX_581A_WIDTH + sx];
              }

          highpass[y * GOODIX_581A_WIDTH + x] =
            residual[y * GOODIX_581A_WIDTH + x] - blur_sum / 9;
        }
    }

  for (int y = 2; y < GOODIX_581A_HEIGHT - 2; y++)
    for (int x = 2; x < GOODIX_581A_WIDTH - 2; x++)
      {
        active_vals[n_active++] = highpass[y * GOODIX_581A_WIDTH + x];
        residual_vals[n_residual++] = residual[y * GOODIX_581A_WIDTH + x];
      }

  gint32 p5 = 0, p95 = 0;
  gint32 r5 = 0, r95 = 0;
  gboolean has_usable_contrast = FALSE;
  if (n_active > 50)
    {
      qsort (active_vals, n_active, sizeof (gint32), compare_ints);
      p5 = active_vals[n_active * 3 / 100];
      p95 = active_vals[n_active * 97 / 100];
      has_usable_contrast = p95 - p5 >= 12;
    }
  if (n_residual > 50)
    {
      qsort (residual_vals, n_residual, sizeof (gint32), compare_ints);
      r5 = residual_vals[n_residual * 5 / 100];
      r95 = residual_vals[n_residual * 95 / 100];
    }

  /* g_message so these numbers show up in the journal without requiring a
   * libfprint debug build during a hardware tuning session. The lag-1 spatial
   * autocorrelation distinguishes coherent ridge structure (positive, roughly
   * 0.2-0.9) from per-pixel noise (near zero).
   */
  double hp_mean = 0.0, hp_var = 0.0, hp_cov_x = 0.0, hp_cov_y = 0.0;
  int n_ac = 0, n_x = 0, n_y = 0;
  for (int y = 2; y < GOODIX_581A_HEIGHT - 2; y++)
    for (int x = 2; x < GOODIX_581A_WIDTH - 2; x++)
      {
        hp_mean += highpass[y * GOODIX_581A_WIDTH + x];
        n_ac++;
      }
  hp_mean /= n_ac > 0 ? n_ac : 1;

  for (int y = 2; y < GOODIX_581A_HEIGHT - 2; y++)
    for (int x = 2; x < GOODIX_581A_WIDTH - 2; x++)
      {
        const double t = highpass[y * GOODIX_581A_WIDTH + x] - hp_mean;
        hp_var += t * t;
      }
  for (int y = 2; y < GOODIX_581A_HEIGHT - 2; y++)
    for (int x = 2; x < GOODIX_581A_WIDTH - 3; x++)
      {
        const int idx = y * GOODIX_581A_WIDTH + x;
        hp_cov_x += (highpass[idx] - hp_mean) * (highpass[idx + 1] - hp_mean);
        n_x++;
      }
  for (int y = 2; y < GOODIX_581A_HEIGHT - 3; y++)
    for (int x = 2; x < GOODIX_581A_WIDTH - 2; x++)
      {
        const int idx = y * GOODIX_581A_WIDTH + x;
        hp_cov_y += (highpass[idx] - hp_mean) *
                    (highpass[idx + GOODIX_581A_WIDTH] - hp_mean);
        n_y++;
      }

  const double ac_x = n_x > 0 && hp_var > 0 ? (hp_cov_x / n_x) / (hp_var / n_ac) : 0.0;
  const double ac_y = n_y > 0 && hp_var > 0 ? (hp_cov_y / n_y) / (hp_var / n_ac) : 0.0;

  g_message ("581a capture: baseline=%.1f scan=%.1f fit_gain=%.4f fit_offset=%.1f "
             "residual[p5=%d p95=%d] highpass[p3=%d p97=%d] ac_x=%.3f ac_y=%.3f "
             "usable=%d",
             n_fit ? sum_baseline / n_fit : 0.0,
             n_fit ? sum_scan / n_fit : 0.0,
             gain, offset, r5, r95, p5, p95, ac_x, ac_y,
             has_usable_contrast);

  FpImage *img = fp_image_new (GOODIX_581A_WIDTH, GOODIX_581A_HEIGHT);
  img->flags |= FPI_IMAGE_PARTIAL;
  img->ppmm = 500.0 / 25.4;

  for (int y = 0; y < GOODIX_581A_HEIGHT; y++)
    {
      for (int x = 0; x < GOODIX_581A_WIDTH; x++)
        {
          int idx = y * GOODIX_581A_WIDTH + x;
          if (!has_usable_contrast || x < 2 || x >= GOODIX_581A_WIDTH - 2 ||
              y < 2 || y >= GOODIX_581A_HEIGHT - 2)
            {
              img->data[idx] = 255;
            }
          else
            {
              gint32 val = (highpass[idx] - p5) * 255 / (p95 - p5);
              if (val < 0) val = 0;
              if (val > 255) val = 255;
              img->data[idx] = (guint8) (255 - val);
            }
        }
    }

  fp_dbg ("581a: Frame processed, reporting native 80x64 image captured for SIGFM!");
  img->ppmm = 500.0 / 25.4;
  goodix_581a_dump_frame (img->data);
  fpi_image_device_image_captured (FP_IMAGE_DEVICE (dev), img);

  if (!self->scan_ssm)
    return;

  /* Advance to AWAIT_UP to wait for user to physically remove their finger */
  fpi_ssm_next_state (ssm);
}

static void
on_581a_touch_up (FpDevice *dev, guint8 *data, guint16 length,
                  gpointer user_data, GError *error)
{
  FpiSsm *ssm = user_data;
  FpiDeviceGoodixTls581a *self = FPI_DEVICE_GOODIXTLS581A (dev);

  if (!self->scan_ssm || self->scan_ssm != ssm)
    {
      if (error)
        g_error_free (error);
      return;
    }

  if (error)
    {
      fp_err ("581a: Touch up error: %s", error->message);
      fpi_ssm_mark_failed (ssm, error);
      return;
    }

  fp_dbg ("581a: Finger physically lifted from sensor!");
  /* Keep calibration_img intact across touches to maintain stable ambient air baseline */
  self->scan_ssm = NULL;
  fpi_ssm_mark_completed (ssm);

  fpi_image_device_report_finger_status (FP_IMAGE_DEVICE (dev), FALSE);
}

static void
scan_581a_run_state (FpiSsm *ssm, FpDevice *dev)
{
  FpiDeviceGoodixTls581a *self = FPI_DEVICE_GOODIXTLS581A (dev);

  /* Each captured image is followed by a physical lift before another scan,
   * allowing libfprint to advance one enrollment stage per touch.
   */
  switch (fpi_ssm_get_cur_state (ssm))
    {
    case SCAN_581A_CALIBRATE:
      if (self->calibration_img)
        {
          fpi_ssm_next_state (ssm);
          return;
        }
      fp_dbg ("581a: Reading ambient baseline...");
      goodix_tls_read_image (dev, self->get_image_mode1,
                             sizeof (self->get_image_mode1),
                             on_581a_calib_read, ssm);
      break;

    case SCAN_581A_ARM_TOUCH:
      fp_dbg ("581a: Arming FDT touch detection...");
      goodix_send_protocol (dev, GOODIX_CMD_MCU_SWITCH_TO_FDT_DOWN,
                            self->fdt_down, sizeof (self->fdt_down),
                            NULL, TRUE, 0, TRUE, on_581a_touch_detected, ssm);
      break;

    case SCAN_581A_CAPTURE:
      fp_dbg ("581a: Capturing Mode 5 image...");
      goodix_tls_read_image (dev, self->get_image_mode5,
                             sizeof (self->get_image_mode5),
                             on_581a_mode5_read, ssm);
      break;

    case SCAN_581A_AWAIT_UP:
      fp_dbg ("581a: Arming FDT finger release detection...");
      goodix_send_protocol (dev, GOODIX_CMD_MCU_SWITCH_TO_FDT_UP,
                            self->fdt_up, sizeof (self->fdt_up),
                            NULL, TRUE, 0, TRUE, on_581a_touch_up, ssm);
      break;
    }
}

static void
scan_581a_complete (FpiSsm *ssm, FpDevice *dev, GError *error)
{
  FpiDeviceGoodixTls581a *self = FPI_DEVICE_GOODIXTLS581A (dev);
  self->scan_ssm = NULL;

  if (error)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        {
          fp_err ("581a scan failed: %s (code: %d)", error->message, error->code);
          fpi_image_device_session_error (FP_IMAGE_DEVICE (dev), error);
        }
      return;
    }

  fp_dbg ("581a scan cycle successfully finished");
}

static void
dev_581a_change_state (FpImageDevice *img_dev, FpiImageDeviceState state)
{
  FpiDeviceGoodixTls581a *self = FPI_DEVICE_GOODIXTLS581A (img_dev);
  FpDevice *dev = FP_DEVICE (img_dev);

  if (state == FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_ON)
    {
      fp_dbg ("581a entering AWAIT_FINGER_ON state");
      self->scan_ssm = fpi_ssm_new (dev, scan_581a_run_state, SCAN_581A_NUM_STATES);
      fpi_ssm_start (self->scan_ssm, scan_581a_complete);
    }
}

static void
dev_581a_deactivate (FpImageDevice *img_dev)
{
  FpiDeviceGoodixTls581a *self = FPI_DEVICE_GOODIXTLS581A (img_dev);
  FpDevice *dev = FP_DEVICE (img_dev);
  GError *error = NULL;

  /* Cancel active async work before releasing the baseline or shutting down
   * TLS because callbacks may still refer to the device state.
   */
  if (self->scan_ssm)
    {
      FpiSsm *ssm = self->scan_ssm;
      self->scan_ssm = NULL;
      fpi_ssm_mark_failed (ssm, g_error_new (G_IO_ERROR, G_IO_ERROR_CANCELLED, "Device deactivated"));
    }

  goodix_reset_state (dev);
  goodix_shutdown_tls (dev, &error);
  g_clear_pointer (&self->calibration_img, g_free);

  fpi_image_device_deactivate_complete (img_dev, error);
}

static void
fpi_device_goodixtls581a_init (FpiDeviceGoodixTls581a *self)
{
  self->calibration_img = NULL;
  self->scan_ssm = NULL;
  self->chip_id = 0;
  self->otp_valid = FALSE;
}

static void
fpi_device_goodixtls581a_finalize (GObject *object)
{
  FpiDeviceGoodixTls581a *self = FPI_DEVICE_GOODIXTLS581A (object);

  g_clear_pointer (&self->calibration_img, g_free);

  G_OBJECT_CLASS (fpi_device_goodixtls581a_parent_class)->finalize (object);
}

static GoodixTls5xxMcuConfig
get_mcu_config (void)
{
  GoodixTls5xxMcuConfig cfg;

  cfg.free_fn = NULL;
  cfg.data = (guint8 *) goodix_581a_fdt_down;
  cfg.data_len = sizeof (goodix_581a_fdt_down);
  return cfg;
}

static FpImage *
process_frame (guint8 * frame)
{
  FpImage * img = fp_image_new (GOODIX_581A_WIDTH, GOODIX_581A_HEIGHT);

  img->flags |= FPI_IMAGE_PARTIAL;
  for (int y = 0; y != GOODIX_581A_HEIGHT; ++y)
    {
      for (int x = 0; x != GOODIX_581A_WIDTH; ++x)
        {
          const int stream_idx = y + x * GOODIX_581A_STREAM_ROWS;
          const int image_idx = x + y * GOODIX_581A_WIDTH;
          img->data[image_idx] = 255 - frame[stream_idx];
        }
    }
  return img;
}

static void
fpi_device_goodixtls581a_class_init (FpiDeviceGoodixTls581aClass * class)
{
  GObjectClass * gobject_class = G_OBJECT_CLASS (class);
  FpiDeviceGoodixTlsClass * gx_class = FPI_DEVICE_GOODIXTLS_CLASS (class);
  FpDeviceClass * dev_class = FP_DEVICE_CLASS (class);
  FpImageDeviceClass * img_dev_class = FP_IMAGE_DEVICE_CLASS (class);
  FpiDeviceGoodixTls5xxClass * xx_cls = FPI_DEVICE_GOODIXTLS5XX_CLASS (class);

  gobject_class->finalize = fpi_device_goodixtls581a_finalize;

  xx_cls->get_mcu_cfg = get_mcu_config;
  xx_cls->process_frame = process_frame;
  xx_cls->scan_height = GOODIX_581A_HEIGHT;
  xx_cls->scan_width = GOODIX_581A_WIDTH;
  xx_cls->raw_header_len = 0;
  xx_cls->raw_footer_len = 4;
  xx_cls->calib_img_payload = goodix_581a_get_image_mode1;
  xx_cls->calib_img_payload_len = sizeof (goodix_581a_get_image_mode1);
  xx_cls->get_img_payload = goodix_581a_get_image_mode5;
  xx_cls->get_img_payload_len = sizeof (goodix_581a_get_image_mode5);

  gx_class->interface = GOODIX_581A_INTERFACE;
  gx_class->ep_in = GOODIX_581A_EP_IN;
  gx_class->ep_out = GOODIX_581A_EP_OUT;
  /* Windows submits 32 KiB bulk-IN URBs to the GM168 and waits 1500 ms
   * (twice) for an image. A padded reply can leave a larger URB incomplete
   * on some hosts, and the image arrives after the 0x20 acknowledgement.
   */
  gx_class->ep_in_max_buf = 0x8000;
  gx_class->image_timeout = 5000;

  dev_class->id = "goodixtls581a";
  dev_class->full_name = "Goodix TLS Fingerprint Sensor 581a (Xiaomi GM168)";
  dev_class->type = FP_DEVICE_TYPE_USB;
  dev_class->id_table = id_table;
  dev_class->nr_enroll_stages = 20;
  dev_class->scan_type = FP_SCAN_TYPE_PRESS;

  img_dev_class->bz3_threshold = 24;
  img_dev_class->img_width = GOODIX_581A_WIDTH;
  img_dev_class->img_height = GOODIX_581A_HEIGHT;
  img_dev_class->use_sigfm = TRUE;
  img_dev_class->activate = dev_activate;
  img_dev_class->deactivate = dev_581a_deactivate;
  img_dev_class->change_state = dev_581a_change_state;

  fpi_device_class_auto_initialize_features (dev_class);
}
