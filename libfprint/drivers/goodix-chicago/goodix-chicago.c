// SPDX-License-Identifier: LGPL-2.1-or-later
/* Facade over the vendored ChicagoHS backend. See goodix-chicago.h.
 * UNVALIDATED ON HARDWARE: synthetic tests only. */

#include "goodix-chicago.h"

#include <gio/gio.h>
#include <string.h>

#include "goodix-chicago-runtime.h"

#include "goodix-chicago-feature.h"
#include "goodix-chicago-match.h"

struct _GoodixChicagoProbe
{
  GoodixChicagoEnrollment      *enrollment;
  GoodixChicagoSubtemplateView  view;
};

GoodixChicagoPreprocessor *
goodix_chicago_new_preprocessor (const guint16 image_base[GOODIX_CHICAGO_PIXELS],
                                  GError       **error)
{
  g_autoptr(GBytes) calibration = NULL;
  GoodixChicagoPreprocessor *preprocessor;

  g_return_val_if_fail (image_base != NULL, NULL);
  calibration = goodix_chicago_calibration_generate (image_base);
  if (!calibration)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                          "goodix-chicago: calibration generation failed");
      return NULL;
    }
  preprocessor = goodix_chicago_preprocessor_new (calibration, image_base,
                                                  error);
  return preprocessor;
}

GoodixChicagoProbe *
goodix_chicago_prepare_probe (GoodixChicagoPreprocessor *preprocessor,
                              const guint16             raw[GOODIX_CHICAGO_PIXELS],
                              GError                   **error)
{
  guint8 enhanced[GOODIX_CHICAGO_FEATURE_PIXELS];
  guint8 resolution_labels[GOODIX_CHICAGO_PIXELS];
  GoodixChicagoFeatureRecord records[GOODIX_CHICAGO_FEATURE_RECORD_LIMIT];
  GoodixChicagoFeatureConsensus consensus;
  GoodixChicagoFeatureLiveAuxiliary live_auxiliary;
  GoodixChicagoMetricData metric_data;
  GoodixChicagoEnrollmentResult result;
  GoodixChicagoProbe *probe = NULL;
  guint active_count = 0;
  guint record_count;
  guint8 quality;
  guint8 coverage;
  GoodixChicagoPreprocessStatus preprocess_status;
  guint resolution_code;
  guint resolution_peak_state;
  gboolean resolution_auxiliary;

  g_return_val_if_fail (preprocessor != NULL, NULL);
  g_return_val_if_fail (raw != NULL, NULL);

  /* Mirrors goodix_chicago_runtime_prepare_probe() minus the
   * print-data / sensor-id boundary. */
  preprocess_status = goodix_chicago_preprocessor_build_enhanced_checked (
    preprocessor, raw, enhanced);
  goodix_chicago_preprocessor_finalize_metrics (
    goodix_chicago_preprocessor_compute_base_quality_from_enhanced (enhanced),
    goodix_chicago_preprocessor_compute_coverage (enhanced),
    &quality, &coverage);
  if (preprocess_status != GOODIX_CHICAGO_PREPROCESS_STATUS_OK)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                   "goodix-chicago: poor capture (preprocess status 0x%x)",
                   preprocess_status);
      return NULL;
    }

  memset (records, 0, sizeof (records));
  record_count = goodix_chicago_feature_extract_subtemplate_full (
    enhanced, records, G_N_ELEMENTS (records), &active_count, &consensus);
  if (record_count == 0)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "goodix-chicago: no features extracted");
      return NULL;
    }

  goodix_chicago_enrollment_build_metric_data (enhanced, &metric_data);
  goodix_chicago_preprocessor_build_resolution_map_full (
    preprocessor, raw, resolution_labels, &resolution_peak_state);
  goodix_chicago_preprocessor_classify_resolution_labels (
    0x18, resolution_labels, GOODIX_CHICAGO_PIXELS,
    GOODIX_CHICAGO_PIXELS, &resolution_code, &resolution_auxiliary);
  metric_data.packed_resolution =
    goodix_chicago_preprocessor_pack_resolution_code (resolution_code);
  goodix_chicago_feature_build_live_auxiliary (
    resolution_peak_state, metric_data.packed_resolution, &live_auxiliary);

  probe = g_new0 (GoodixChicagoProbe, 1);
  probe->enrollment = goodix_chicago_enrollment_new ();
  if (!goodix_chicago_enrollment_insert_first (
        probe->enrollment, records, record_count, active_count,
        quality, coverage, &metric_data, &result, error))
    {
      g_clear_pointer (&probe->enrollment, goodix_chicago_enrollment_free);
      g_free (probe);
      return NULL;
    }
  if (!goodix_chicago_enrollment_get_subtemplate (probe->enrollment, 0,
                                                  &probe->view))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "goodix-chicago: could not expose probe view");
      g_clear_pointer (&probe->enrollment, goodix_chicago_enrollment_free);
      g_free (probe);
      return NULL;
    }
  probe->view.density_positive_percent = consensus.positive_percent;
  probe->view.density_class = consensus.density_class;
  probe->view.density_inactive_count = consensus.inactive_count;
  probe->view.live_auxiliary = live_auxiliary;
  return probe;
}

void
goodix_chicago_probe_free (GoodixChicagoProbe *probe)
{
  if (!probe)
    return;
  g_clear_pointer (&probe->enrollment, goodix_chicago_enrollment_free);
  g_free (probe);
}

gboolean
goodix_chicago_enroll_first (GoodixChicagoEnrollment *enrollment,
                             GoodixChicagoProbe      *probe,
                             GError                  **error)
{
  g_return_val_if_fail (enrollment != NULL, FALSE);
  g_return_val_if_fail (probe != NULL, FALSE);
  /* A probe is already a single-subtemplate enrollment; re-inserting
   * its view is not the upstream first-sample path. Instead the
   * caller enrolls the probe's enrollment directly: the facade
   * rejects the empty-gallery case here so the driver enrolls by
   * inserting the probe's own subtemplate into a fresh gallery. */
  if (goodix_chicago_enrollment_get_count (enrollment) != 0)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "goodix-chicago: enroll_first on non-empty gallery");
      return FALSE;
    }
  {
    GoodixChicagoEnrollmentResult result;
    return goodix_chicago_enrollment_insert_first (
      enrollment, probe->view.records, probe->view.record_count,
      probe->view.active_count, probe->view.quality, probe->view.coverage,
      probe->view.metric_data, &result, error);
  }
}

gboolean
goodix_chicago_enroll_next (GoodixChicagoEnrollment *enrollment,
                            GoodixChicagoProbe      *probe,
                            GError                  **error)
{
  g_return_val_if_fail (enrollment != NULL, FALSE);
  g_return_val_if_fail (probe != NULL, FALSE);
  if (goodix_chicago_enrollment_get_count (enrollment) == 0)
    return goodix_chicago_enroll_first (enrollment, probe, error);
  {
    GoodixChicagoEnrollmentResult result;
    if (goodix_chicago_enrollment_get_count (enrollment) == 1)
      return goodix_chicago_enrollment_insert_second (
        enrollment, probe->view.records, probe->view.record_count,
        probe->view.active_count, probe->view.quality, probe->view.coverage,
        probe->view.metric_data, &result, error);
    return goodix_chicago_enrollment_insert_next (
      enrollment, probe->view.records, probe->view.record_count,
      probe->view.active_count, probe->view.quality, probe->view.coverage,
      probe->view.metric_data, &result, error);
  }
}

gdouble
goodix_chicago_match (GoodixChicagoEnrollment *gallery,
                      GoodixChicagoProbe      *probe,
                      GError                  **error)
{
  gint32 score;

  g_return_val_if_fail (gallery != NULL, -1.0);
  g_return_val_if_fail (probe != NULL, -1.0);
  if (goodix_chicago_enrollment_get_count (gallery) == 0)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "goodix-chicago: empty gallery");
      return -1.0;
    }
  if (probe->view.record_count == 0 || probe->view.records == NULL ||
      probe->view.metric_data == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "goodix-chicago: empty probe");
      return -1.0;
    }
  score = goodix_chicago_match_score_template_type24 (
    gallery, &probe->view, GOODIX_CHICAGO_RUNTIME_SELECTOR_THRESHOLD);
  if (score <= 0)
    return 0.0;
  return (gdouble) score / 100.0;
}
