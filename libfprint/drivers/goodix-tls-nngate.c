/*
 * Goodix TLS scalar quality gate — see goodix-tls-nngate.h.
 * Feature definitions match docs/goodix-tls-unification/nn-spike/spike.py
 * exactly (same percentile index formula, threshold, and hf_energy
 * definition) so C goldens can be pinned against the Python spike.
 */

#include "goodix-tls-nngate.h"

#include <math.h>

#define GOODIX_TLS_NNGATE_ACTIVE_T 24

static int
compare_guint8 (gconstpointer a, gconstpointer b)
{
  gint va = *(const guint8 *) a;
  gint vb = *(const guint8 *) b;
  return (va > vb) - (va < vb);
}

static void
features_common (const guint8 *stripe,
                 guint        width,
                 guint        height,
                 GoodixTlsNNGateFeatures *out)
{
  gsize n = (gsize) width * height;
  gdouble sum = 0, var = 0;
  guint active = 0;
  g_autofree guint8 *sorted = NULL;
  gdouble hf = 0;
  gsize hf_cnt = 0;

  if (n == 0 || !stripe || !out)
    {
      if (out)
        memset (out, 0, sizeof (*out));
      return;
    }

  for (gsize i = 0; i < n; i++)
    {
      sum += stripe[i];
      if (stripe[i] > GOODIX_TLS_NNGATE_ACTIVE_T)
        active++;
    }
  out->mean = sum / n;
  out->active_fraction = (gdouble) active / (gdouble) n;

  sorted = g_malloc (n);
  memcpy (sorted, stripe, n);
  qsort (sorted, n, sizeof (guint8), compare_guint8);
  out->p95_minus_p5 =
    (gdouble) sorted[(gsize) (0.95 * (n - 1))] -
    (gdouble) sorted[(gsize) (0.05 * (n - 1))];

  for (gsize i = 0; i < n; i++)
    var += (stripe[i] - out->mean) * (stripe[i] - out->mean);
  out->stddev = sqrt (var / n);

  for (guint y = 0; y < height; y++)
    for (guint x = 0; x + 1 < width; x++)
      {
        hf += fabs ((gdouble) stripe[y * width + x + 1] -
                    (gdouble) stripe[y * width + x]);
        hf_cnt++;
      }
  out->hf_energy = hf_cnt ? (hf / (gdouble) hf_cnt) : 0.0;
}

void
goodix_tls_nngate_features_presence (const guint8 *stripe,
                                     guint         width,
                                     guint         height,
                                     GoodixTlsNNGateFeatures *out)
{
  features_common (stripe, width, height, out);
  out->mad_vs_prev = 0.0;
}

void
goodix_tls_nngate_features_keep (const guint8 *stripe,
                                 const guint8 *prev_stripe,
                                 guint         width,
                                 guint         height,
                                 GoodixTlsNNGateFeatures *out)
{
  features_common (stripe, width, height, out);
  if (prev_stripe == NULL)
    {
      out->mad_vs_prev = 0.0;
      return;
    }
  gsize n = (gsize) width * height;
  gdouble tot = 0;
  for (gsize i = 0; i < n; i++)
    tot += fabs ((gdouble) stripe[i] - (gdouble) prev_stripe[i]);
  out->mad_vs_prev = tot / (gdouble) n;
}

gdouble
goodix_tls_nngate_score (const GoodixTlsNNGateModel *model,
                         const GoodixTlsNNGateFeatures *features)
{
  const gdouble *values[6] = { &features->mean, &features->active_fraction,
                               &features->p95_minus_p5, &features->stddev,
                               &features->hf_energy, &features->mad_vs_prev };
  gdouble z = model->bias;

  for (guint i = 0; i < model->n; i++)
    z += model->w[i] * (*values[i] - model->mu[i]) / model->sd[i];
  return z;
}

gboolean
goodix_tls_nngate_predict (const GoodixTlsNNGateModel *model,
                           const GoodixTlsNNGateFeatures *features)
{
  return goodix_tls_nngate_score (model, features) >= 0;
}

/* Synthetic-only spike fit (seed 22194, 4000 samples/class, presence
 * task). The spike's keep-model fit is not exported; this table is
 * presence-only and UNVALIDATED on hardware. */
static const gdouble nn_gate_mu[5] = { 49.7651, 0.729406, 60.1668, 19.6296, 14.2574 };
static const gdouble nn_gate_sd[5] = { 29.1418, 0.324078, 42.4504, 14.6985, 7.80936 };
static const gdouble nn_gate_w[5] = { 2.0399, 0.994938, 2.50037, 2.37295, 0.313841 };
static const gdouble nn_gate_bias = 1.73395;

const GoodixTlsNNGateModel GOODIX_TLS_NNGATE_PRESENCE_MODEL = {
  .mu = nn_gate_mu, .sd = nn_gate_sd, .w = nn_gate_w,
  .bias = nn_gate_bias, .n = 5,
};

/* Keep model: same spike, keep/drop task (seed 22194). */
static const gdouble nn_keep_mu[6] = { 83.7849, 0.923688, 114.94, 38.6346, 23.6007, 22.2228 };
static const gdouble nn_keep_sd[6] = { 19.4281, 0.110136, 23.3295, 8.2919, 5.40529, 23.757 };
static const gdouble nn_keep_w[6] = { 0.259489, -0.211616, -0.385539, -0.0421006, -0.0784499, 5.53108 };
static const gdouble nn_keep_bias = 1.80629;

const GoodixTlsNNGateModel GOODIX_TLS_NNGATE_KEEP_MODEL = {
  .mu = nn_keep_mu, .sd = nn_keep_sd, .w = nn_keep_w,
  .bias = nn_keep_bias, .n = 6,
};
