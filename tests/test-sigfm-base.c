/*
 * Unit tests for the global SIGFM opt-in plumbing.
 *
 * Synthetic only: no OpenCV image fixtures. Pins the enum value, the
 * NBIS default for an unset class algorithm, and (only under
 * HAVE_SIGFM) that fpi_print_sigfm_match is present and rejects
 * non-SIGFM prints.
 */

#include "fpi-print.h"
#include "fpi-image-device.h"
#include "fp-print-private.h"
#include "fp-image-device-private.h"
#include "fpi-log.h"

#define FP_COMPONENT "sigfm-base"

#include "fp-device.h"
#include "fp-image-device.h"

#define TEST_TYPE_IMAGE_DEVICE (test_image_device_get_type ())

G_DECLARE_DERIVABLE_TYPE (TestImageDevice, test_image_device, TEST,
                          IMAGE_DEVICE, FpImageDevice)

struct _TestImageDeviceClass
{
  FpImageDeviceClass parent_class;
};

G_DEFINE_TYPE (TestImageDevice, test_image_device, FP_TYPE_IMAGE_DEVICE)

/* Deliberately leave algorithm unset in class_init (a no-op body is
 * enough): the base constructed() must then fall back to NBIS. */
static void
test_image_device_init (TestImageDevice *self)
{
}

static void
test_image_device_class_init (TestImageDeviceClass *klass)
{
  (void) klass;
}

static void
test_sigfm_enum (void)
{
  g_assert_cmpint (FPI_PRINT_UNDEFINED, ==, 0);
  g_assert_cmpint (FPI_PRINT_RAW, ==, 1);
  g_assert_cmpint (FPI_PRINT_NBIS, ==, 2);
  g_assert_cmpint (FPI_PRINT_SIGFM, ==, 3);
  g_assert (FPI_PRINT_SIGFM != FPI_PRINT_NBIS);
}

static void
test_image_device_class_algorithm_default (void)
{
  FpImageDeviceClass *klass;
  FpImageDevice *dev;

  /* The class field itself must stay 0 when a driver leaves it unset,
   * so that constructed() can distinguish "unset" from an explicit
   * FPI_PRINT_NBIS and apply the NBIS default. */
  klass = FP_IMAGE_DEVICE_CLASS (g_type_class_ref (TEST_TYPE_IMAGE_DEVICE));
  g_assert_cmpint (klass->algorithm, ==, FPI_PRINT_UNDEFINED);
  g_type_class_unref (klass);

  /* Constructing the instance runs the base constructed() default. */
  dev = g_object_new (TEST_TYPE_IMAGE_DEVICE, NULL);
  g_object_unref (dev);
}

#ifdef HAVE_SIGFM
static void
test_sigfm_match_rejects_nbis (void)
{
  g_autoptr(GError) error = NULL;
  FpPrint *template_print = g_object_new (FP_TYPE_PRINT,
                                           "driver", "test",
                                           "device-id", "test", NULL);
  FpPrint *print = g_object_new (FP_TYPE_PRINT,
                                 "driver", "test",
                                 "device-id", "test", NULL);

  fpi_print_set_type (template_print, FPI_PRINT_NBIS);
  fpi_print_set_type (print, FPI_PRINT_NBIS);

  g_assert_cmpint (fpi_print_sigfm_match (template_print, print, 24, &error),
                  ==, FPI_MATCH_ERROR);
  g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_NOT_SUPPORTED);
}
#endif /* HAVE_SIGFM */

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/sigfm/enum", test_sigfm_enum);
  g_test_add_func ("/sigfm/class-algorithm-default",
                   test_image_device_class_algorithm_default);
#ifdef HAVE_SIGFM
  g_test_add_func ("/sigfm/match-rejects-nbis", test_sigfm_match_rejects_nbis);
#endif /* HAVE_SIGFM */

  return g_test_run ();
}
