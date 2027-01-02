/*
 * FPrint Print handling - Private APIs
 * Copyright (C) 2007 Daniel Drake <dsd@gentoo.org>
 * Copyright (C) 2019 Benjamin Berg <bberg@redhat.com>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#define FP_COMPONENT "print"
#include "fpi-log.h"

#include <config.h>
#include "fp-print-private.h"
#include "fpi-device.h"
#include "fpi-print.h"
#ifdef HAVE_SIGFM
#include "sigfm/sigfm.hpp"
#endif /* HAVE_SIGFM */
#include "fpi-compat.h"
#ifdef HAVE_GOODIX_CHICAGO
#include "drivers/goodix-chicago/goodix-chicago.h"
#include "drivers/goodix-chicago/goodix-chicago-match.h"
#include "drivers/goodix-chicago/goodix-chicago-runtime.h"
#endif /* HAVE_GOODIX_CHICAGO */
#ifdef HAVE_GOODIX_ENCLAVE
#include "drivers/goodix-enclave/goodix-enclave.h"
#endif /* HAVE_GOODIX_ENCLAVE */
#ifdef HAVE_GOODIX_TOUCH
#include "drivers/goodix-touch/goodix-touch.h"
#endif /* HAVE_GOODIX_TOUCH */

/**
 * SECTION: fpi-print
 * @title: Internal FpPrint
 * @short_description: Internal fingerprint handling routines
 *
 * Interaction with prints and their storage. See also the public
 * #FpPrint routines.
 */

/**
 * fpi_print_add_print:
 * @print: A #FpPrint
 * @add: Print to append to @print
 *
 * Appends the single #FPI_PRINT_NBIS or #FPI_PRINT_SIGFM print from @add
 * to the collection of prints in @print. Both print objects need to be of
 * the same type for this to work.
 */
void
fpi_print_add_print (FpPrint *print, FpPrint *add)
{
  g_return_if_fail (print->type == FPI_PRINT_NBIS ||
                    print->type == FPI_PRINT_SIGFM ||
                    print->type == FPI_PRINT_CHICAGO ||
#ifdef HAVE_GOODIX_ENCLAVE
                    print->type == FPI_PRINT_ENCLAVE ||
#endif
#ifdef HAVE_GOODIX_TOUCH
                    print->type == FPI_PRINT_GOODIX_TOUCH ||
#endif
                    FALSE);
  g_return_if_fail (add->type == print->type);
  g_return_if_fail (add->prints->len > 0);

  g_assert (add->prints->len == 1);
#ifdef HAVE_SIGFM
  if (print->type == FPI_PRINT_SIGFM)
    g_ptr_array_add (print->prints,
                     (void *) sigfm_copy_info (add->prints->pdata[0]));
  else
#endif /* HAVE_SIGFM */
#ifdef HAVE_GOODIX_CHICAGO
  if (print->type == FPI_PRINT_CHICAGO)
    {
      GBytes *src = g_ptr_array_index (add->prints, 0);
      g_ptr_array_add (print->prints,
                       g_bytes_new (g_bytes_get_data (src, NULL),
                                    g_bytes_get_size (src)));
    }
  else
#endif /* HAVE_GOODIX_CHICAGO */
#ifdef HAVE_GOODIX_ENCLAVE
  if (print->type == FPI_PRINT_ENCLAVE)
    {
      GBytes *src = g_ptr_array_index (add->prints, 0);
      g_ptr_array_add (print->prints,
                       g_bytes_new (g_bytes_get_data (src, NULL),
                                    g_bytes_get_size (src)));
    }
  else
#endif /* HAVE_GOODIX_ENCLAVE */
#ifdef HAVE_GOODIX_TOUCH
  if (print->type == FPI_PRINT_GOODIX_TOUCH)
    {
      GBytes *src = g_ptr_array_index (add->prints, 0);
      g_ptr_array_add (print->prints, g_bytes_ref (src));
    }
  else
#endif /* HAVE_GOODIX_TOUCH */
    g_ptr_array_add (print->prints,
                     g_memdup2 (add->prints->pdata[0], sizeof (struct xyt_struct)));
}

/**
 * fpi_print_set_type:
 * @print: A #FpPrint
 * @type: The newly type of the print data
 *
 * This function can only be called exactly once. Drivers should
 * call it after creating a new print, or to initialize the template
 * print passed during enrollment.
 */
void
fpi_print_set_type (FpPrint     *print,
                    FpiPrintType type)
{
  g_return_if_fail (FP_IS_PRINT (print));
  /* We only allow setting this once! */
  g_return_if_fail (print->type == FPI_PRINT_UNDEFINED);

  print->type = type;
  if (print->type == FPI_PRINT_NBIS || print->type == FPI_PRINT_SIGFM ||
      print->type == FPI_PRINT_CHICAGO ||
      print->type == FPI_PRINT_ENCLAVE ||
      print->type == FPI_PRINT_GOODIX_TOUCH)
    {
      GDestroyNotify free_func = g_free;

      g_assert_null (print->prints);
      if (print->type == FPI_PRINT_CHICAGO ||
          print->type == FPI_PRINT_ENCLAVE ||
          print->type == FPI_PRINT_GOODIX_TOUCH)
        free_func = (GDestroyNotify) g_bytes_unref;
#ifdef HAVE_SIGFM
      else if (print->type == FPI_PRINT_SIGFM)
        free_func = (GDestroyNotify) sigfm_free_info;
#endif
      print->prints = g_ptr_array_new_with_free_func (free_func);
    }
  g_object_notify (G_OBJECT (print), "fpi-type");
}

/**
 * fpi_print_set_device_stored:
 * @print: A #FpPrint
 * @device_stored: Whether the print is stored on the device or not
 *
 * Drivers must set this to %TRUE for any print that is really a handle
 * for data that is stored on the device itself.
 */
void
fpi_print_set_device_stored (FpPrint *print,
                             gboolean device_stored)
{
  g_return_if_fail (FP_IS_PRINT (print));

  print->device_stored = device_stored;
  g_object_notify (G_OBJECT (print), "device-stored");
}

/* XXX: This is the old version, but wouldn't it be smarter to instead
 * use the highest quality mintutiae? Possibly just using bz_prune from
 * upstream? */
static void
minutiae_to_xyt (struct fp_minutiae *minutiae,
                 int                 bwidth,
                 int                 bheight,
                 struct xyt_struct  *xyt)
{
  int i;
  struct fp_minutia *minutia;
  struct minutiae_struct c[MAX_FILE_MINUTIAE];

  /* struct xyt_struct uses arrays of MAX_BOZORTH_MINUTIAE (200) */
  int nmin = min (minutiae->num, MAX_BOZORTH_MINUTIAE);

  for (i = 0; i < nmin; i++)
    {
      minutia = minutiae->list[i];

      lfs2nist_minutia_XYT (&c[i].col[0], &c[i].col[1], &c[i].col[2],
                            minutia, bwidth, bheight);
      c[i].col[3] = sround (minutia->reliability * 100.0);

      if (c[i].col[2] > 180)
        c[i].col[2] -= 360;
    }

  qsort ((void *) &c, (size_t) nmin, sizeof (struct minutiae_struct),
         sort_x_y);

  for (i = 0; i < nmin; i++)
    {
      xyt->xcol[i]     = c[i].col[0];
      xyt->ycol[i]     = c[i].col[1];
      xyt->thetacol[i] = c[i].col[2];
    }
  xyt->nrows = nmin;
}

/**
 * fpi_print_add_from_image:
 * @print: A #FpPrint
 * @image: A #FpImage
 * @error: Return location for error
 *
 * Extracts the minutiae from the given image and adds it to @print of
 * type #FPI_PRINT_NBIS.
 *
 * The @image will be kept so that API users can get retrieve it e.g.
 * for debugging purposes.
 *
 * Returns: %TRUE on success
 */
gboolean
fpi_print_add_from_image (FpPrint *print,
                          FpImage *image,
                          GError **error)
{
  GPtrArray *minutiae;
  struct fp_minutiae _minutiae;
  struct xyt_struct *xyt;

  if ((print->type != FPI_PRINT_NBIS && print->type != FPI_PRINT_SIGFM &&
       print->type != FPI_PRINT_CHICAGO
#ifdef HAVE_GOODIX_ENCLAVE
       && print->type != FPI_PRINT_ENCLAVE
#endif
#ifdef HAVE_GOODIX_TOUCH
       && print->type != FPI_PRINT_GOODIX_TOUCH
#endif
       ) ||
      !image)
    {
      g_set_error (error,
                   G_IO_ERROR,
                   G_IO_ERROR_INVALID_DATA,
                   "Cannot add print data from image!");
      return FALSE;
    }

#ifdef HAVE_SIGFM
  if (print->type == FPI_PRINT_SIGFM)
    {
      SigfmImgInfo *info = fp_image_get_sigfm_info (image);
      if (!info)
        {
          g_set_error (error,
                       G_IO_ERROR,
                       G_IO_ERROR_INVALID_DATA,
                       "No SIGFM info found in image or not yet extracted!");
          return FALSE;
        }
      g_ptr_array_add (print->prints, info);
      goto done;
    }
#endif /* HAVE_SIGFM */
#ifdef HAVE_GOODIX_ENCLAVE
  if (print->type == FPI_PRINT_ENCLAVE)
    {
      GoodixEnclaveProbe *probe = fp_image_get_enclave_probe (image);
      g_autoptr(GBytes) packed = NULL;
      if (!probe || probe->packed_template == NULL)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                       "No enclave probe found in image or not yet extracted!");
          return FALSE;
        }
      packed = g_bytes_new (probe->packed_template, probe->packed_len);
      g_ptr_array_add (print->prints, g_bytes_ref (packed));
      goto done;
    }
#endif /* HAVE_GOODIX_ENCLAVE */
#ifdef HAVE_GOODIX_TOUCH
  if (print->type == FPI_PRINT_GOODIX_TOUCH)
    {
      GBytes *packed = fp_image_get_touch_probe (image);
      if (!packed)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                       "No goodix-touch probe found in image or not yet extracted!");
          return FALSE;
        }
      g_ptr_array_add (print->prints, g_bytes_ref (packed));
      goto done;
    }
#endif /* HAVE_GOODIX_TOUCH */
#ifdef HAVE_GOODIX_CHICAGO
  if (print->type == FPI_PRINT_CHICAGO)
    {
      GoodixChicagoProbe *probe = fp_image_get_chicago_probe (image);
      GoodixChicagoEnrollment *gallery = NULL;
      g_autoptr(GBytes) packed = NULL;
      if (!probe)
        {
          g_set_error (error,
                       G_IO_ERROR,
                       G_IO_ERROR_INVALID_DATA,
                       "No Chicago probe found in image or not yet extracted!");
          return FALSE;
        }
      gallery = goodix_chicago_enrollment_new ();
      if (!goodix_chicago_enroll_first (gallery, probe, error))
        {
          goodix_chicago_enrollment_free (gallery);
          return FALSE;
        }
      packed = goodix_chicago_enrollment_pack (gallery, error);
      goodix_chicago_enrollment_free (gallery);
      if (!packed)
        return FALSE;
      g_ptr_array_add (print->prints, g_bytes_ref (packed));
      goto done;
    }
#endif /* HAVE_GOODIX_CHICAGO */

  minutiae = fp_image_get_minutiae (image);
  if (!minutiae || minutiae->len == 0)
    {
      g_set_error (error,
                   G_IO_ERROR,
                   G_IO_ERROR_INVALID_DATA,
                   "No minutiae found in image or not yet detected!");
      return FALSE;
    }

  _minutiae.num = minutiae->len;
  _minutiae.list = (struct fp_minutia **) minutiae->pdata;
  _minutiae.alloc = minutiae->len;

  xyt = g_new0 (struct xyt_struct, 1);
  minutiae_to_xyt (&_minutiae, image->width, image->height, xyt);
  g_ptr_array_add (print->prints, xyt);

done:
  g_clear_object (&print->image);
  print->image = g_object_ref (image);
  g_object_notify (G_OBJECT (print), "image");

  return TRUE;
}

/**
 * fpi_print_bz3_match:
 * @template: A #FpPrint containing one or more prints
 * @print: A newly scanned #FpPrint to test
 * @bz3_threshold: The BZ3 match threshold
 * @error: Return location for error
 *
 * Match the newly scanned @print (containing exactly one print) against the
 * prints contained in @template which will have been stored during enrollment.
 *
 * Both @template and @print need to be of type #FPI_PRINT_NBIS for this to
 * work.
 *
 * Returns: Whether the prints match, @error will be set if #FPI_MATCH_ERROR is returned
 */
FpiMatchResult
fpi_print_bz3_match (FpPrint *template, FpPrint *print, gint bz3_threshold, GError **error)
{
  struct xyt_struct *pstruct;
  gint probe_len;
  gint i;

  /* XXX: Use a different error type? */
  if (template->type != FPI_PRINT_NBIS || print->type != FPI_PRINT_NBIS)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_NOT_SUPPORTED,
                                         "It is only possible to match NBIS type print data");
      return FPI_MATCH_ERROR;
    }

  if (print->prints->len != 1)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                         "New print contains more than one print!");
      return FPI_MATCH_ERROR;
    }

  pstruct = g_ptr_array_index (print->prints, 0);
  probe_len = bozorth_probe_init (pstruct);

  for (i = 0; i < template->prints->len; i++)
    {
      struct xyt_struct *gstruct;
      gint score;
      gstruct = g_ptr_array_index (template->prints, i);
      score = bozorth_to_gallery (probe_len, pstruct, gstruct);
      fp_dbg ("score %d/%d", score, bz3_threshold);

      if (score >= bz3_threshold)
        return FPI_MATCH_SUCCESS;
    }

  return FPI_MATCH_FAIL;
}

#ifdef HAVE_SIGFM
/**
 * fpi_print_sigfm_match:
 * @template: A #FpPrint containing one or more prints
 * @print: A newly scanned #FpPrint to test
 * @bz3_threshold: The SIGFM match threshold (score, not a BZ3 score)
 * @error: Return location for error
 *
 * Match the newly scanned @print (containing exactly one print) against the
 * prints contained in @template which will have been stored during enrollment.
 *
 * Both @template and @print need to be of type #FPI_PRINT_SIGFM for this to
 * work.
 *
 * Returns: Whether the prints match, @error will be set if #FPI_MATCH_ERROR is returned
 */
FpiMatchResult
fpi_print_sigfm_match (FpPrint *template, FpPrint *print,
                       gint     bz3_threshold, GError **error)
{
  gint i;

  if (template->type != FPI_PRINT_SIGFM || print->type != FPI_PRINT_SIGFM)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_NOT_SUPPORTED,
                                          "It is only possible to match SIGFM type print data");
      return FPI_MATCH_ERROR;
    }

  if (print->prints->len != 1)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                         "New print contains more than one print!");
      return FPI_MATCH_ERROR;
    }

  for (i = 0; i < template->prints->len; i++)
    {
      SigfmImgInfo *pinfo = g_ptr_array_index (template->prints, i);
      SigfmImgInfo *against = g_ptr_array_index (print->prints, 0);
      gint score = sigfm_match_score (pinfo, against);

      if (score < 0)
        {
          *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_DATA_INVALID,
                                             "error in sigfm_match_score");
          return FPI_MATCH_ERROR;
        }
      fp_dbg ("sigfm score %d/%d", score, bz3_threshold);
      if (score >= bz3_threshold)
        return FPI_MATCH_SUCCESS;
    }

  return FPI_MATCH_FAIL;
}
#endif /* HAVE_SIGFM */

#ifdef HAVE_GOODIX_CHICAGO
/**
 * fpi_print_chicago_match:
 * @template: A #FpPrint containing one or more packed Chicago galleries
 * @print: A newly scanned #FpPrint (exactly one probe view)
 * @threshold: Unused; acceptance is the upstream type-24 scheduler's
 *   positive-score rule (see goodix_chicago_match()).
 * @error: Return location for error
 *
 * Match the newly scanned @print against each packed gallery in
 * @template using the shared ChicagoHS matcher.
 *
 * Returns: Whether the prints match
 */
FpiMatchResult
fpi_print_chicago_match (FpPrint *template, FpPrint *print,
                         gint     threshold, GError **error)
{
  (void) threshold; /* caller passes NBIS bz3_threshold; Chicago uses its own scale */
  gint i;
  GBytes *probe_bytes;
  const guint8 *pdata;
  gsize psize;
  GoodixChicagoEnrollment *probe_enrollment = NULL;
  GoodixChicagoSubtemplateView probe_view;
  guint scored = 0;

  if (template->type != FPI_PRINT_CHICAGO || print->type != FPI_PRINT_CHICAGO)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_NOT_SUPPORTED,
                                         "It is only possible to match Chicago type print data");
      return FPI_MATCH_ERROR;
    }

  if (print->prints->len != 1)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                         "New print contains more than one print!");
      return FPI_MATCH_ERROR;
    }

  /* Unpack probe once outside the gallery loop. */
  probe_bytes = g_ptr_array_index (print->prints, 0);
  pdata = g_bytes_get_data (probe_bytes, NULL);
  psize = g_bytes_get_size (probe_bytes);
  probe_enrollment = goodix_chicago_enrollment_unpack (pdata, psize, error);
  if (!probe_enrollment)
    return FPI_MATCH_ERROR;
  if (!goodix_chicago_enrollment_get_subtemplate (probe_enrollment, 0,
                                                  &probe_view))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "goodix-chicago: probe enrollment has no subtemplate");
      goodix_chicago_enrollment_free (probe_enrollment);
      return FPI_MATCH_ERROR;
    }

  for (i = 0; i < template->prints->len; i++)
    {
      GBytes *gallery_bytes = g_ptr_array_index (template->prints, i);
      const guint8 *data = g_bytes_get_data (gallery_bytes, NULL);
      gsize size = g_bytes_get_size (gallery_bytes);
      GoodixChicagoEnrollment *gallery = NULL;
      g_autoptr(GError) sub_error = NULL;
      gdouble score;

      gallery = goodix_chicago_enrollment_unpack (data, size, &sub_error);
      if (!gallery)
        {
          fp_warn ("chicago: skipping corrupt subtemplate %d: %s",
                   i, sub_error ? sub_error->message : "unpack failed");
          continue;
        }
      scored++;
      score = goodix_chicago_match_score_template_type24 (
        gallery, &probe_view, GOODIX_CHICAGO_RUNTIME_SELECTOR_THRESHOLD);
      score = score > 0 ? (gdouble) score / 100.0 : 0.0;
      goodix_chicago_enrollment_free (gallery);
      if (score < 0.0)
        continue;
      fp_dbg ("chicago score %f", score);
      if (score >= GOODIX_CHICAGO_MATCH_THRESHOLD)
        {
          goodix_chicago_enrollment_free (probe_enrollment);
          return FPI_MATCH_SUCCESS;
        }
    }

  goodix_chicago_enrollment_free (probe_enrollment);
  if (template->prints->len > 0 && scored == 0)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_DATA_INVALID,
                                         "All Chicago gallery subtemplates failed to unpack");
      return FPI_MATCH_ERROR;
    }
  return FPI_MATCH_FAIL;
}
#endif /* HAVE_GOODIX_CHICAGO */


#ifdef HAVE_GOODIX_ENCLAVE
/* UNVALIDATED enclave matcher dispatch. */
FpiMatchResult
fpi_print_enclave_match (FpPrint *template, FpPrint *print,
                         gint     threshold, GError **error)
{
  (void) threshold; /* caller passes NBIS bz3_threshold; enclave uses [0,1] scale */
  if (template->type != FPI_PRINT_ENCLAVE || print->type != FPI_PRINT_ENCLAVE)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_NOT_SUPPORTED,
                                         "It is only possible to match enclave type print data");
      return FPI_MATCH_ERROR;
    }
  if (print->prints->len != 1)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                         "New print contains more than one print!");
      return FPI_MATCH_ERROR;
    }

  /* Unpack probe once outside the template loop. */
  GBytes *pb = g_ptr_array_index (print->prints, 0);
  GoodixEnclaveTemplate *probe_tpl = goodix_enclave_template_unpack (pb, error);
  if (!probe_tpl)
    return FPI_MATCH_ERROR;
  guint probe_count = 0;
  const GoodixEnclaveFeature *probe_feats =
    goodix_enclave_template_features (probe_tpl, &probe_count);

  gdouble best_score = 0.0;
  guint scored = 0;
  for (guint i = 0; i < template->prints->len; i++)
    {
      GBytes *tb = g_ptr_array_index (template->prints, i);
      g_autoptr(GError) sub_error = NULL;
      GoodixEnclaveTemplate *tpl = goodix_enclave_template_unpack (tb, &sub_error);
      if (!tpl)
        {
          fp_warn ("enclave: skipping corrupt subtemplate %u: %s",
                   i, sub_error ? sub_error->message : "unpack failed");
          continue;
        }
      scored++;
      gdouble score = goodix_enclave_match_features (tpl, probe_feats, probe_count);
      goodix_enclave_template_free (tpl);
      if (score > best_score)
        best_score = score;
      fp_dbg ("enclave sub[%u] score %f (threshold %f)",
              i, score, GOODIX_ENCLAVE_ACCEPT_THRESHOLD);
      if (score >= GOODIX_ENCLAVE_ACCEPT_THRESHOLD)
        {
          goodix_enclave_template_free (probe_tpl);
          return FPI_MATCH_SUCCESS;
        }
    }
  goodix_enclave_template_free (probe_tpl);
  if (template->prints->len > 0 && scored == 0)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_DATA_INVALID,
                                         "All enclave template subtemplates failed to unpack");
      return FPI_MATCH_ERROR;
    }
  fp_dbg ("enclave best score %f -> FAIL", best_score);
  return FPI_MATCH_FAIL;
}
#endif /* HAVE_GOODIX_ENCLAVE */

#ifdef HAVE_GOODIX_TOUCH
FpiMatchResult
fpi_print_touch_match (FpPrint *template, FpPrint *print,
                       gint     threshold, GError **error)
{
  GoodixTouchOptions opts = goodix_touch_default_options ();
  g_autoptr(GoodixTouchTemplate) probe_tpl = NULL;
  GBytes *pb = NULL;
  gdouble best_score = 0.0;
  guint scored = 0;

  (void) threshold; /* caller passes NBIS bz3_threshold; touch uses [0,1] profile scale */
  if (template->type != FPI_PRINT_GOODIX_TOUCH ||
      print->type != FPI_PRINT_GOODIX_TOUCH)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_NOT_SUPPORTED,
                                         "It is only possible to match goodix-touch print data");
      return FPI_MATCH_ERROR;
    }
  if (print->prints->len != 1)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                         "New print contains more than one print!");
      return FPI_MATCH_ERROR;
    }

  pb = g_ptr_array_index (print->prints, 0);
  probe_tpl = goodix_touch_template_unpack (pb, NULL, error);
  if (!probe_tpl || goodix_touch_template_count (probe_tpl) < 1)
    return FPI_MATCH_ERROR;

  for (guint i = 0; i < template->prints->len; i++)
    {
      GBytes *tb = g_ptr_array_index (template->prints, i);
      g_autoptr(GError) sub_error = NULL;
      g_autoptr(GoodixTouchTemplate) tpl =
        goodix_touch_template_unpack (tb, NULL, &sub_error);
      GoodixTouchMatchDetail detail;

      if (!tpl)
        {
          fp_warn ("goodix-touch: skipping corrupt subtemplate %u: %s",
                   i, sub_error ? sub_error->message : "unpack failed");
          continue;
        }
      scored++;
      if (goodix_touch_template_match_tpl (&opts, tpl, probe_tpl, &detail))
        {
          fp_dbg ("goodix-touch sub[%u] MATCH score=%.3f geom=%.3f ridge=%.3f "
                  "sec=%.3f ov=%.2f in=%u",
                  i, detail.score, detail.geom_score, detail.ridge_score,
                  detail.secondary_score, detail.overlap_ratio, detail.inliers);
          return FPI_MATCH_SUCCESS;
        }
      if (detail.score > best_score)
        best_score = detail.score;
      fp_dbg ("goodix-touch sub[%u] score=%.3f geom=%.3f ridge=%.3f "
              "sec=%.3f ov=%.2f in=%u",
              i, detail.score, detail.geom_score, detail.ridge_score,
              detail.secondary_score, detail.overlap_ratio, detail.inliers);
    }
  if (template->prints->len > 0 && scored == 0)
    {
      *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_DATA_INVALID,
                                         "All goodix-touch subtemplates failed to unpack");
      return FPI_MATCH_ERROR;
    }
  fp_dbg ("goodix-touch best score %.3f -> FAIL", best_score);
  return FPI_MATCH_FAIL;
}
#endif /* HAVE_GOODIX_TOUCH */

/**
 * fpi_print_generate_user_id:
 * @print: #FpPrint to generate the ID for
 *
 * Generates a string identifier for the represented print. This identifier
 * encodes some metadata about the print. It also includes a random string
 * and may be assumed to be unique.
 *
 * This is useful if devices are able to store a string identifier, but more
 * storing more metadata may be desirable. In effect, this means the driver
 * can provide somewhat more meaningful data to fp_device_list_prints().
 *
 * The generated ID may be truncated after 23 characters. However, more space
 * is required to include the username, and it is recommended to store at
 * at least 31 bytes.
 *
 * The generated format may change in the future. It is versioned though and
 * decoding should remain functional.
 *
 * Returns: A unique string of 23 + strlen(username) characters
 */
gchar *
fpi_print_generate_user_id (FpPrint *print)
{
  const gchar *username = NULL;
  gchar *user_id = NULL;
  const GDate *date;
  gint y = 0, m = 0, d = 0;
  gint32 rand_id = 0;

  g_assert (print);
  date = fp_print_get_enroll_date (print);
  if (date && g_date_valid (date))
    {
      y = g_date_get_year (date);
      m = g_date_get_month (date);
      d = g_date_get_day (date);
    }

  username = fp_print_get_username (print);
  if (!username)
    username = "nobody";

  if (g_strcmp0 (g_getenv ("FP_DEVICE_EMULATION"), "1") == 0)
    rand_id = 0;
  else
    rand_id = g_random_int ();

  user_id = g_strdup_printf ("FP1-%04d%02d%02d-%X-%08X-%s",
                             y, m, d,
                             fp_print_get_finger (print),
                             rand_id,
                             username);

  return user_id;

}

/**
 * fpi_print_fill_from_user_id:
 * @print: #FpPrint to fill metadata into
 * @user_id: An ID that was likely encoded using fpi_print_generate_user_id()
 *
 * This is the reverse operation of fpi_print_generate_user_id(), allowing
 * the driver to encode some print metadata in a string.
 *
 * Returns: Whether a valid ID was found
 */
gboolean
fpi_print_fill_from_user_id (FpPrint *print, const char *user_id)
{
  g_return_val_if_fail (user_id, FALSE);

  /* The format has 24 bytes at the start and some dashes in the right places */
  if (g_str_has_prefix (user_id, "FP1-") && strlen (user_id) >= 24 &&
      user_id[12] == '-' && user_id[14] == '-' && user_id[23] == '-')
    {
      g_autofree gchar *copy = g_strdup (user_id);
      g_autoptr(GDate) date = NULL;
      gint32 date_ymd;
      gint32 finger;
      gchar *username;
      /* Try to parse information from the string. */

      copy[12] = '\0';
      date_ymd = g_ascii_strtod (copy + 4, NULL);
      if (date_ymd > 0)
        date = g_date_new_dmy (date_ymd % 100,
                               (date_ymd / 100) % 100,
                               date_ymd / 10000);
      else
        date = g_date_new ();

      fp_print_set_enroll_date (print, date);

      copy[14] = '\0';
      finger = g_ascii_strtoll (copy + 13, NULL, 16);
      fp_print_set_finger (print, finger);

      /* We ignore the next chunk, it is just random data.
       * Then comes the username; nobody is the default if the metadata
       * is unknown */
      username = copy + 24;
      if (strlen (username) > 0 && g_strcmp0 (username, "nobody") != 0)
        fp_print_set_username (print, username);

      return TRUE;
    }

  return FALSE;
}
