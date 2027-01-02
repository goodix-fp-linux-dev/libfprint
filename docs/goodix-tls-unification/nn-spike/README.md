# nn-spike — THROWAWAY, NOT IN THE BUILD

Offline, synthetic-only experiment backing
[`../nn-quality-gate-design.md`](../nn-quality-gate-design.md).

- `spike.py` — generates synthetic 168×48 stripes (ridge-like periodic
  patterns + noise + flat backgrounds), extracts the six pinned scalar
  features, trains a tiny logistic gate, reports held-out accuracy,
  and exports a C static-table snippet (`model_export.h`).
- `model_export.h` — **generated** by `spike.py`. Regenerated on every
  run; do not hand-edit. Presence model only (6-column spike export —
  see the design doc §6 caveat).

No biometric data, no sensor data, no driver code. numpy if available,
pure stdlib otherwise (reduced sample count). Deterministic:
`python3 spike.py --seed 22194 --samples 4000`.

This directory is deliberately outside meson and must stay that way.
