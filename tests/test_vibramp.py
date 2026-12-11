"""Functional and numerical tests for the vibramp package.

Run with::

    python -m pip install numpy
    python tests/test_vibramp.py

The test compares the high-performance backend against an independent,
straightforward double precision NumPy implementation of the same semantics.
"""

import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import vibramp


def reference_profile(x, m, exclusion):
    n = x.shape[0]
    w = n - m + 1
    inv_m = 1.0 / m
    valid = np.zeros(w, dtype=bool)
    mean = np.zeros(w)
    sstd = np.zeros(w)
    for i in range(w):
        block = x[i:i + m]
        if not np.isfinite(block).all():
            continue
        mu = block.sum() * inv_m
        var = ((block - mu) ** 2).sum() * inv_m
        if not (var > 1e-12):
            continue
        valid[i] = True
        mean[i] = mu
        sstd[i] = np.sqrt(var)

    dist = np.full(w, np.inf)
    nn = np.full(w, -1, dtype=np.int64)
    for i in range(w):
        if not valid[i]:
            continue
        best, best_j = np.inf, -1
        for j in range(w):
            if not valid[j] or abs(i - j) <= exclusion:
                continue
            dot = float(np.dot(x[i:i + m], x[j:j + m]))
            corr = (dot - m * mean[i] * mean[j]) / (
                m * sstd[i] * sstd[j])
            corr = min(1.0, max(-1.0, corr))
            sq = max(0.0, 2.0 * m * (1.0 - corr))
            d = np.sqrt(sq)
            if d < best:
                best, best_j = d, j
        dist[i], nn[i] = best, best_j
    return dist, nn


def compare(name, x, m, exclusion=None, tol=1e-9):
    exclusion = m // 2 if exclusion is None else exclusion
    res = vibramp.matrix_profile(x, m, exclusion=exclusion)
    ref_d, ref_n = reference_profile(np.asarray(x, dtype=np.float64),
                                     m, exclusion)
    d, n = res["distances"], res["neighbours"]
    assert d.shape == ref_d.shape
    idx_ok = (n == ref_n) | ((n < 0) & (ref_n < 0))
    assert idx_ok.all(), (name, "index mismatch",
                          np.flatnonzero(~idx_ok)[:5], n[:10], ref_n[:10])
    finite = np.isfinite(ref_d)
    err = np.abs(d[finite] - ref_d[finite])
    scale = np.maximum(1.0, np.abs(ref_d[finite]))
    assert (err <= tol * scale).all(), (name, "distance error", err.max())
    if finite.any():
        expected_anom = int(np.argmax(np.where(finite, ref_d, -np.inf)))
        assert res["anomaly_index"] == expected_anom
    print("PASS", name, "backend=", vibramp.backend())


def main():
    rng = np.random.default_rng(42)

    for m in (1, 2, 7, 32, 64, 257):
        compare("random m=%d" % m, rng.standard_normal(900), m)

    gaps = rng.standard_normal(600)
    gaps[100] = np.nan
    gaps[101] = np.inf
    gaps[300] = -np.inf
    compare("gaps", gaps, 32)

    flat = rng.standard_normal(800) * 0.01
    flat[200:260] = 3.5
    flat[500:516] = 0.0
    compare("flat", flat, 16)

    offset = 1.0e9 + rng.standard_normal(1000) * 1e-3
    compare("dc-offset", offset, 50)

    tiny = 1.0 + rng.standard_normal(500) * 5e-13
    compare("tiny-variance", tiny, 10)

    dup = rng.standard_normal(400)
    dup[200:224] = dup[20:44]
    res = vibramp.matrix_profile(dup, 24)
    assert res["distances"][20] == 0.0
    assert res["neighbours"][20] == 200
    assert res["neighbours"][200] == 20
    print("PASS duplicate tie -> smallest index")

    all_nan = np.full(200, np.nan)
    res = vibramp.matrix_profile(all_nan, 16)
    assert np.isinf(res["distances"]).all()
    assert (res["neighbours"] == -1).all()
    assert res["anomaly_index"] == -1
    print("PASS all-nan")

    # Multi-dimensional input.
    multi = rng.standard_normal((700, 3))
    res = vibramp.matrix_profile(multi, 32, return_all=True)
    assert len(res["channels"]) == 3
    for c, (cd, cn) in enumerate(res["channels"]):
        rd, rn = reference_profile(multi[:, c], 32, 16)
        assert (cn == rn).all()
        finite = np.isfinite(rd)
        assert np.abs(cd[finite] - rd[finite]).max() < 1e-9
    print("PASS multi-dimensional")

    print("ALL PYTHON TESTS PASSED (backend=%s, lib=%s)" %
          (vibramp.backend(), vibramp.shared_library_path()))


if __name__ == "__main__":
    main()
