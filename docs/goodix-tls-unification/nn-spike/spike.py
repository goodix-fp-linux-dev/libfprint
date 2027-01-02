#!/usr/bin/env python3
"""THROWAWAY SPIKE -- NOT part of the libfprint build. Do not ship.

Offline, synthetic-only quality-gate experiment for the 55a2 stripe pipeline
(see ../nn-quality-gate-design.md). Generates synthetic 168x48 stripes
(ridge-like periodic patterns + noise + flat backgrounds), extracts the
six scalar features the design pins, trains a tiny logistic gate, and
reports held-out accuracy. No biometric data, no sensor data, no driver
code is touched. Uses numpy if available, else pure stdlib with a reduced
sample count. Deterministic: fixed seed, fixed splits.

Run:  python3 spike.py [--seed 22194] [--samples 4000]
Exports the fitted weights as a C static-table snippet (model_export.h)
to demonstrate the "model as static table" deployment shape.
"""

import argparse, json, math, os, random, sys

try:
    import numpy as np
    HAVE_NUMPY = True
except ImportError:  # pragma: no cover
    HAVE_NUMPY = False

W, H = 168, 48            # GOODIX55A2_STRIPE_WIDTH / _HEIGHT
ACTIVE_T = 24             # goodix55a2_finger_metrics threshold
KEEP_MAD = 22             # GOODIX55A2_STRIPE_KEEP_MAD

# ---------------------------------------------------------------- features
# Order is pinned by the design doc; do not reorder without bumping the
# feature-version constant in the doc.
FEATURE_NAMES = ["mean", "active_fraction", "p95_minus_p5", "stddev",
                 "hf_energy", "mad_vs_prev"]

def features(frame, prev=None):
    """frame: 2-D sequence HxW of 0..255 values. Returns list of 6 floats."""
    flat = [float(v) for row in frame for v in row]
    n = len(flat)
    mean = sum(flat) / n
    active = sum(1 for v in flat if v > ACTIVE_T) / n
    srt = sorted(flat)
    p5, p95 = srt[int(0.05 * (n - 1))], srt[int(0.95 * (n - 1))]
    var = sum((v - mean) ** 2 for v in flat) / n
    hf = 0.0; cnt = 0
    for row in frame:
        for x in range(len(row) - 1):
            hf += abs(float(row[x + 1]) - float(row[x])); cnt += 1
    hf /= max(cnt, 1)
    mad = 0.0
    if prev is not None:
        tot = 0; cnt = 0
        for r1, r2 in zip(frame, prev):
            for a, b in zip(r1, r2):
                tot += abs(float(a) - float(b)); cnt += 1
        mad = tot / max(cnt, 1)
    return [mean, active, p95 - p5, math.sqrt(var), hf, mad]

# ---------------------------------------------------------------- generators
def gen_flat(rng):
    """Empty-sensor frame: low base + Gaussian noise (+ occasional gradient)."""
    base = rng.uniform(8, 45)
    sigma = rng.uniform(2, 14)
    grad = rng.uniform(-1, 1) if rng.random() < 0.4 else 0.0
    if HAVE_NUMPY:
        a = np.clip(np.random.normal(base, sigma, (H, W)), 0, 255)
        if grad: a += grad * np.linspace(0, 18, W)[None, :]
        return np.clip(a, 0, 255).round().astype(np.int32)
    return [[min(255, max(0, round(rng.gauss(base + grad * (x / W) * 18, sigma))))
             for x in range(W)] for _ in range(H)]

def gen_ridge(rng, weak=False):
    """Ridge-like frame: quasi-periodic stripes along x with vertical phase
    wobble, plus noise. `weak` lowers contrast to overlap the flat class."""
    period = rng.uniform(7, 11)
    amp = rng.uniform(25, 45) if weak else rng.uniform(60, 140)
    base = rng.uniform(20, 60)
    sigma = rng.uniform(5, 15)
    phase0 = rng.uniform(0, 2 * math.pi)
    wobble = rng.uniform(0.3, 1.2)          # phase drift across rows
    cover = rng.uniform(0.35, 1.0) if rng.random() < 0.3 else 1.0  # partial
    xcut = int(W * cover)
    def val(x, y):
        v = base + amp * (0.5 - 0.5 * math.cos(2 * math.pi * (x / period)
                                               + phase0 + wobble * y / H))
        if x >= xcut:
            v = base * 0.6                 # uncovered part: near-empty
        return v
    if HAVE_NUMPY:
        xs = np.arange(W)[None, :]; ys = np.arange(H)[:, None]
        a = base + amp * (0.5 - 0.5 * np.cos(2 * np.pi * (xs / period)
                                             + phase0 + wobble * ys / H))
        a[:, xcut:] = base * 0.6
        return np.clip(a + np.random.normal(0, sigma, (H, W)), 0, 255).round().astype(np.int32)
    return [[min(255, max(0, round(val(x, y) + rng.gauss(0, sigma))))
             for x in range(W)] for y in range(H)]

def gen_pair(rng):
    """(prev, curr, is_new): duplicate = same ridge + fresh noise;
    new = ridge shifted by >=3 px (genuinely new finger area)."""
    prev = gen_ridge(rng)
    if rng.random() < 0.5:                                   # duplicate
        if HAVE_NUMPY:
            curr = np.clip(prev + np.random.normal(0, rng.uniform(2, 6), (H, W)), 0, 255).round().astype(np.int32)
        else:
            curr = [[min(255, max(0, round(float(v) + rng.gauss(0, 4)))) for v in row] for row in prev]
        return prev, curr, 0
    shift = rng.randint(3, 10)                               # new area
    if HAVE_NUMPY:
        curr = np.roll(prev, shift, axis=1)
    else:
        curr = [row[shift:] + row[:shift] for row in prev]
    return prev, curr, 1

# ---------------------------------------------------------------- training
def fit_logistic(X, y, epochs=300, lr=0.5, l2=1e-3):
    """Plain-batch logistic regression. Returns (weights, bias, mu, sd)."""
    n, d = len(X), len(X[0])
    mu = [sum(r[j] for r in X) / n for j in range(d)]
    sd = [math.sqrt(sum((r[j] - mu[j]) ** 2 for r in X) / n) or 1.0 for j in range(d)]
    Z = [[(r[j] - mu[j]) / sd[j] for j in range(d)] for r in X]
    w = [0.0] * d; b = 0.0
    for _ in range(epochs):
        gw = [0.0] * d; gb = 0.0
        for zi, yi in zip(Z, y):
            p = 1.0 / (1.0 + math.exp(-(sum(wj * zj for wj, zj in zip(w, zi)) + b)))
            err = p - yi
            for j in range(d): gw[j] += err * zi[j]
            gb += err
        for j in range(d): w[j] -= lr * (gw[j] / n + l2 * w[j])
        b -= lr * gb / n
    return w, b, mu, sd

def predict(w, b, mu, sd, feats):
    z = sum(wj * ((fj - mj) / sj) for wj, fj, mj, sj in zip(w, feats, mu, sd)) + b
    return 1 if z >= 0 else 0

def best_stump(X, y):
    """Best single-feature threshold (either direction). Returns (j, thr, dir, acc)."""
    best = None
    for j in range(len(X[0])):
        vals = sorted(set(r[j] for r in X))
        for thr in vals[::max(1, len(vals) // 40)]:
            for direction in (1, -1):
                acc = sum(1 for r, t in zip(X, y) if ((r[j] >= thr) == (direction > 0)) == bool(t)) / len(X)
                if best is None or acc > best[3]: best = (j, thr, direction, acc)
    return best

def report(name, X, y, pred, rule=None):
    tp = sum(1 for p, t in zip(pred, y) if p == 1 and t == 1)
    tn = sum(1 for p, t in zip(pred, y) if p == 0 and t == 0)
    fp = sum(1 for p, t in zip(pred, y) if p == 1 and t == 0)
    fn = sum(1 for p, t in zip(pred, y) if p == 0 and t == 1)
    acc = (tp + tn) / len(y)
    line = (f"{name}: acc={acc:.4f}  TP={tp} TN={tn} FP={fp} FN={fn} "
            f"(n={len(y)}, pos={sum(y)}, neg={len(y)-sum(y)})")
    if rule is not None:
        line += f"  | baseline {rule[0]}: acc={rule[1]:.4f}"
    print(line)
    return acc

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seed", type=int, default=22194)
    ap.add_argument("--samples", type=int, default=4000)
    a = ap.parse_args()
    rng = random.Random(a.seed)
    if HAVE_NUMPY: np.random.seed(a.seed)
    n_per = a.samples // 2 if HAVE_NUMPY else max(200, a.samples // 8)

    # ---- Task A: finger presence (ridge vs flat/empty) ----
    X, y = [], []
    for _ in range(n_per):
        f = gen_ridge(rng, weak=rng.random() < 0.35); X.append(features(f)); y.append(1)
    for _ in range(n_per):
        X.append(features(gen_flat(rng))); y.append(0)
    idx = list(range(len(X))); rng.shuffle(idx)
    cut = int(0.7 * len(idx)); tr, te = idx[:cut], idx[cut:]
    w, b, mu, sd = fit_logistic([X[i] for i in tr], [y[i] for i in tr])
    pred = [predict(w, b, mu, sd, X[i]) for i in te]
    presence_y_test = [y[i] for i in te]
    mean_only = sum(1 for i in te if (X[i][0] >= 18) == bool(y[i])) / len(te)   # FINGER_ON_MEAN
    report("presence logistic", [X[i] for i in te], [y[i] for i in te], pred,
           rule=("mean>=18", mean_only))
    stump = best_stump([X[i] for i in tr], [y[i] for i in tr])
    print(f"presence best-stump (train): feature={FEATURE_NAMES[stump[0]]} "
          f"thr={stump[1]:.3f} dir={'+' if stump[2] > 0 else '-'} acc={stump[3]:.4f}")

    # ---- Task B: keep/drop (shifted = new area vs near-duplicate) ----
    X2, y2 = [], []
    for _ in range(n_per):
        prev, curr, lab = gen_pair(rng)
        X2.append(features(curr, prev)); y2.append(lab)
    idx = list(range(len(X2))); rng.shuffle(idx)
    cut = int(0.7 * len(idx)); tr, te = idx[:cut], idx[cut:]
    w2, b2, mu2, sd2 = fit_logistic([X2[i] for i in tr], [y2[i] for i in tr])
    pred2 = [predict(w2, b2, mu2, sd2, X2[i]) for i in te]
    mad_rule = sum(1 for i in te if (X2[i][5] >= KEEP_MAD) == bool(y2[i])) / len(te)
    report("keep logistic", [X2[i] for i in te], [y2[i] for i in te], pred2,
           rule=(f"MAD>={KEEP_MAD}", mad_rule))

    # ---- Export presence model as a C static table (deployment shape) ----
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "model_export.h")
    with open(out, "w") as fh:
        fh.write("/* GENERATED by nn-spike/spike.py -- THROWAWAY, synthetic-only fit.\n"
                 " * Do not ship without hardware validation. Feature order:\n"
                 " * mean, active_fraction, p95_minus_p5, stddev, hf_energy, mad_vs_prev */\n"
                 "#pragma once\n")
        fh.write(f"static const gdouble nn_gate_mu[{len(mu)}] = {{{', '.join(f'{v:.6g}' for v in mu)}}};\n")
        fh.write(f"static const gdouble nn_gate_sd[{len(sd)}] = {{{', '.join(f'{v:.6g}' for v in sd)}}};\n")
        fh.write(f"static const gdouble nn_gate_w[{len(w)}] = {{{', '.join(f'{v:.6g}' for v in w)}}};\n")
        fh.write(f"static const gdouble nn_gate_bias = {b:.6g};\n")
    print(f"wrote {out} (presence model only; keep-model fit in-memory)")
    print(json.dumps({"seed": a.seed, "numpy": HAVE_NUMPY, "n_per_class": n_per,
                      "presence_acc": (sum(1 for p, t in zip(pred, presence_y_test) if p == t) / len(presence_y_test)),
                      "keep_acc": (sum(1 for p, t in zip(pred2, [y2[i] for i in te]) if p == t) / len(te)),
                      "keep_mad_baseline": mad_rule}))

if __name__ == "__main__":
    main()
