#!/usr/bin/env python3
"""Acceptance self-check for the fastknn native vector retrieval deliverable.

Run:
    python verify.py            # fast correctness + moderate speed check
    python verify.py --full    # full 1,000,000 x 128 base / 100,000 queries

The script compares the native module against the NumPy brute-force reference
with the same deterministic tie-break (score order, then ascending index).
It exits non-zero if any hard requirement fails.
"""

from __future__ import annotations

import json
import os
import resource
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import fastknn
from fastknn import FastKNN, knn_search, brute_force_topk, benchmark


PASS = "PASS"
FAIL = "FAIL"
results: list[dict] = []


def record(name: str, ok: bool, detail: str = "") -> bool:
    results.append({"check": name, "status": PASS if ok else FAIL, "detail": detail})
    print(f"[{PASS if ok else FAIL}] {name} {detail}")
    return ok


def recall_set(pred: np.ndarray, ref: np.ndarray, k: int) -> float:
    total = 0
    hits = 0
    for p, r in zip(pred, ref):
        ps = set(int(x) for x in p[:k])
        rs = set(int(x) for x in r[:k])
        hits += len(ps & rs)
        total += k
    return hits / max(total, 1)


def ordered_match(pred: np.ndarray, ref: np.ndarray) -> float:
    if pred.shape != ref.shape:
        return 0.0
    return float(np.mean(pred == ref))


def check_edge_cases() -> int:
    failures = 0
    d = 128

    # 1) all-zero base and query: every score ties -> ascending indices.
    n = 64
    base0 = np.zeros((n, d), dtype=np.float32)
    q0 = np.zeros((1, d), dtype=np.float32)
    for metric in ("ip", "l2"):
        idx = knn_search(base0, q0, k=10, metric=metric)
        ok = idx.shape == (1, 10) and np.array_equal(idx[0], np.arange(10, dtype=np.int64))
        failures += 0 if record(f"zero-vectors-{metric}", ok, f"first={idx[0, :5].tolist()}") else 1

    # 2) duplicate groups with exact tie expansion.
    rng = np.random.default_rng(123)
    base = rng.standard_normal((24, d), dtype=np.float32) * 0.01
    q = np.ones((1, d), dtype=np.float32)
    for i in (0, 5, 10):
        base[i] = 1.0
    for i in (1, 6):
        base[i, :64] = 1.0
    idx_ip = knn_search(base, q, k=6, metric="ip")[0]
    expect = np.array([0, 5, 10, 1, 6], dtype=np.int64)
    ok = np.array_equal(idx_ip[:5], expect)
    failures += 0 if record("duplicate-groups-ip-tie", ok, f"got={idx_ip[:6].tolist()}") else 1
    idx_l2 = knn_search(base, q, k=6, metric="l2")[0]
    ok = np.array_equal(idx_l2[:5], expect)
    failures += 0 if record("duplicate-groups-l2-tie", ok, f"got={idx_l2[:6].tolist()}") else 1

    # 3) distinct vectors with an exact cross-group score tie -> index order.
    base2 = np.zeros((N2 := 32, d), dtype=np.float32)
    base2[2, 0] = 100.0
    base2[7, 0] = 2.0
    base2[7, 1] = 3.0
    base2[8, 0] = 1.0
    base2[8, 1] = 4.0
    idx = knn_search(base2, q, k=3, metric="ip")[0]
    ok = idx[0] == 2 and idx[1] == 7 and idx[2] == 8
    failures += 0 if record("exact-cross-tie-index-order", ok, f"got={idx.tolist()}") else 1

    # 4) K > N clamps to N columns and stays correct.
    small = rng.standard_normal((3, d), dtype=np.float32)
    idx = knn_search(small, q, k=100, metric="ip")
    ref = brute_force_topk(small, q, k=100, metric="ip")
    ok = idx.shape == (1, 3) and np.array_equal(idx, ref)
    failures += 0 if record("k-greater-than-n", ok, f"shape={idx.shape}") else 1

    # 5) non-128 dimension generic path.
    b7 = rng.standard_normal((500, 7), dtype=np.float32)
    q7 = rng.standard_normal((4, 7), dtype=np.float32)
    for metric in ("ip", "l2"):
        pred = knn_search(b7, q7, k=10, metric=metric)
        ref = brute_force_topk(b7, q7, k=10, metric=metric)
        ok = recall_set(pred, ref, 10) == 1.0
        failures += 0 if record(f"dimension-7-{metric}", ok) else 1

    # 6) dtype / contiguity handling: float64 input and transposed view.
    b64 = base.astype(np.float64)
    idx64 = knn_search(b64, q.astype(np.float64), k=6, metric="ip")
    ok = idx64.dtype == np.int64 and np.array_equal(idx64[0, :5], expect)
    failures += 0 if record("float64-input-conversion", ok, f"dtype={idx64.dtype}") else 1
    bt = np.asfortranarray(base)
    idxt = knn_search(bt, q, k=6, metric="ip")
    ok = np.array_equal(idxt, idx_ip)
    failures += 0 if record("fortran-contiguous-input", ok) else 1

    # 7) class API and aliases.
    index = FastKNN(base, metric="ip")
    via_class = index.search(q, k=6)
    ok = np.array_equal(via_class, idx_ip)
    failures += 0 if record("class-api-FastKNN", ok, repr(index)) else 1
    import vector_retrieval as vr
    ok = np.array_equal(vr.knn_search(base, q, k=6), idx_ip)
    failures += 0 if record("alias-module-vector_retrieval", ok) else 1
    return failures


def check_random_correctness(n: int, m: int, k: int) -> int:
    failures = 0
    rng = np.random.default_rng(20261211)
    base = rng.standard_normal((n, 128), dtype=np.float32)
    queries = rng.standard_normal((m, 128), dtype=np.float32)
    for metric in ("ip", "l2"):
        pred = knn_search(base, queries, k=k, metric=metric)
        ref = brute_force_topk(base, queries, k=k, metric=metric)
        rec = recall_set(pred, ref, k)
        om = ordered_match(pred, ref)
        ok = rec == 1.0 and pred.shape == ref.shape and pred.dtype == np.int64
        failures += 0 if record(
            f"random-correctness-{metric}-n{n}-m{m}-k{k}", ok,
            f"set_recall={rec:.6f} ordered_exact={om:.6f}",
        ) else 1
    return failures


def check_speedup() -> int:
    n, m, k = 200_000, 2_000, 100
    rng = np.random.default_rng(7)
    base = rng.standard_normal((n, 128), dtype=np.float32)
    queries = rng.standard_normal((m, 128), dtype=np.float32)
    failures = 0
    for metric in ("ip", "l2"):
        t0 = time.perf_counter()
        ref = brute_force_topk(base, queries, k=k, metric=metric)
        t_ref = time.perf_counter() - t0
        knn_search(base, queries[:64], k=k, metric=metric)  # warmup
        t0 = time.perf_counter()
        pred = knn_search(base, queries, k=k, metric=metric)
        t_native = time.perf_counter() - t0
        rec = recall_set(pred, ref, k)
        speedup = t_ref / max(t_native, 1e-9)
        ok = rec == 1.0 and speedup >= 5.0
        failures += 0 if record(
            f"speedup-{metric}-vs-numpy-script", ok,
            f"ref={t_ref:.3f}s native={t_native:.3f}s speedup={speedup:.1f}x recall={rec:.4f}",
        ) else 1
    return failures


def check_full_scale() -> int:
    n, d, m, k = 1_000_000, 128, int(os.environ.get("FASTKNN_FULL_Q", "100000")), 100
    rng = np.random.default_rng(20261211)
    base = rng.standard_normal((n, d), dtype=np.float32)
    queries = rng.standard_normal((m, d), dtype=np.float32)
    failures = 0
    for metric in ("ip", "l2"):
        knn_search(base, queries[:128], k=k, metric=metric)  # warmup
        t0 = time.perf_counter()
        pred = knn_search(base, queries, k=k, metric=metric)
        dt = time.perf_counter() - t0
        rss_mb = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss / 1024.0
        # Reference on a prefix for 100% recall; full reference timing below.
        pm = min(m, 1024)
        ref = brute_force_topk(base, queries[:pm], k=k, metric=metric)
        rec = recall_set(pred[:pm], ref, k)
        ok = rec == 1.0
        failures += 0 if record(
            f"full-scale-{metric}", ok,
            f"N={n} M={m} K={k} time={dt:.1f}s rss={rss_mb:.0f}MB prefix_recall={rec:.6f}",
        ) else 1
    return failures


def main() -> int:
    full = "--full" in sys.argv
    quick = "--quick" in sys.argv
    print(f"fastknn {fastknn.__version__} native={fastknn._native.native_available()} "
          f"backend={fastknn._native.version_string()}")
    failures = 0
    failures += check_edge_cases()
    failures += check_random_correctness(20_000 if quick else 100_000, 256, 100)
    if not quick:
        failures += check_speedup()
    if full:
        failures += check_full_scale()
    summary = {"failures": failures, "checks": results}
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "bench", "verify_report.json")
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "w", encoding="utf-8") as fh:
        json.dump(summary, fh, indent=2, ensure_ascii=False)
    print(f"\n{'ALL CHECKS PASSED' if failures == 0 else f'{failures} CHECK GROUPS FAILED'}")
    print(f"report written to {out}")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
