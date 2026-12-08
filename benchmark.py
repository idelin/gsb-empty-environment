#!/usr/bin/env python3
"""Performance and equivalence gate for mc_dtw.

Target workload (from the task contract): 500 float64 multichannel
sequences, 16 channels, lengths around 800 (deterministic 770..830
cluster-structured trajectories), all 124,750 unordered pairs, a symmetric
Sakoe-Chiba window and a cutoff for early-abandon.

The native C extension is timed on the FULL batch.  The pure-Python
reference and the NumPy-vectorized reference are timed on deterministic
representative pair samples and extrapolated to the full pair count (the
full pure-Python/NumPy loops would take hours).  The script also cross
checks sampled native costs against the NumPy reference.

Usage:
    python benchmark.py                 # build if needed + run gate
    python benchmark.py --full-numpy    # also run NumPy on every pair
    python benchmark.py --no-gate       # report only, no 50x assertion
"""
from __future__ import annotations

import argparse
import math
import os
import random
import sys
import time

ROOT = os.path.dirname(os.path.abspath(__file__))
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)

from bootstrap import ensure_extension  # noqa: E402

ensure_extension()

import mc_dtw  # noqa: E402
from mc_dtw import default_threads, pairwise_distances  # noqa: E402
from mc_dtw.reference import dtw_pair_reference  # noqa: E402

try:
    import numpy as np  # noqa: F401

    from mc_dtw.numpy_ref import dtw_pair_numpy  # noqa: E402

    HAS_NUMPY = True
except ImportError:  # pragma: no cover
    HAS_NUMPY = False


N_SEQUENCES = 500
CHANNELS = 16
WINDOW = 64
CUTOFF = 3000.0
LENGTH_MIN = 770
LENGTH_MAX = 830
SEED = 20261209


def generate_batch(n: int = N_SEQUENCES, channels: int = CHANNELS,
                   seed: int = SEED):
    """Deterministic cluster-structured multichannel trajectories.

    Mirrors the generator in tools/c_core_check.c so the C harness can
    reproduce the same cost regime.  Uses NumPy when available; otherwise
    returns nested Python lists (the native API normalizes them).
    """
    if HAS_NUMPY:
        rng = np.random.default_rng(seed)
        lengths = rng.integers(LENGTH_MIN, LENGTH_MAX + 1, size=n)
        sequences = []
        channel_index = np.arange(channels, dtype=np.float64)
        amplitude_a = 0.55 + 0.05 * channel_index
        amplitude_b = 0.25 + 0.02 * channel_index
        for i in range(n):
            length = int(lengths[i])
            cluster = i % 8
            time_axis = np.arange(length, dtype=np.float64) / length
            jitter = float(rng.uniform(-0.15, 0.15))
            phase = 0.6 * cluster + 0.35 * channel_index + jitter
            motif_a = amplitude_a[None, :] * np.cos(
                2.0 * math.pi * time_axis[:, None]
                * (1.5 + 0.25 * cluster) + phase[None, :]
            )
            motif_b = amplitude_b[None, :] * np.sin(
                2.0 * math.pi * time_axis[:, None]
                * (0.7 + 0.10 * cluster) + 0.2 * channel_index[None, :]
            )
            noise = rng.uniform(-0.15, 0.15, size=(length, channels))
            sequence = np.ascontiguousarray(
                motif_a + motif_b + noise, dtype=np.float64
            )
            sequences.append(sequence)
        return sequences

    rng = random.Random(seed)
    sequences = []
    for i in range(n):
        length = rng.randint(LENGTH_MIN, LENGTH_MAX)
        cluster = i % 8
        jitter = rng.uniform(-0.15, 0.15)
        frames = []
        for t in range(length):
            u = t / length
            frame = []
            for c in range(channels):
                phase = 0.6 * cluster + 0.35 * c + jitter
                value = (
                    (0.55 + 0.05 * c)
                    * math.cos(2.0 * math.pi * u * (1.5 + 0.25 * cluster)
                               + phase)
                    + (0.25 + 0.02 * c)
                    * math.sin(2.0 * math.pi * u * (0.7 + 0.10 * cluster)
                               + 0.2 * c)
                    + rng.uniform(-0.15, 0.15)
                )
                frame.append(value)
            frames.append(frame)
        sequences.append(frames)
    return sequences


def sample_pairs(n: int, count: int, seed: int = 424242):
    rng = random.Random(seed)
    pairs = set()
    while len(pairs) < count:
        i = rng.randrange(n)
        j = rng.randrange(n)
        if i == j:
            continue
        if i > j:
            i, j = j, i
        pairs.add((i, j))
    return sorted(pairs)


def median(values):
    ordered = sorted(values)
    mid = len(ordered) // 2
    if len(ordered) % 2:
        return ordered[mid]
    return 0.5 * (ordered[mid - 1] + ordered[mid])


def timed_call(fn, *args, **kwargs):
    start = time.perf_counter()
    result = fn(*args, **kwargs)
    return result, time.perf_counter() - start


def run(args) -> int:
    print("=" * 72)
    print("mc_dtw performance gate")
    print(f"native extension available: {mc_dtw.native_available()}")
    print(f"NumPy baseline available: {HAS_NUMPY}")
    print(f"default native threads: {default_threads()}")
    print("=" * 72)

    sequences = generate_batch(args.n, args.channels)
    lengths = [len(s) if hasattr(s, "__len__") else s.shape[0]
               for s in sequences]
    mean_len = sum(lengths) / len(lengths)
    print(f"batch: N={args.n} channels={args.channels} "
          f"length min={min(lengths)} max={max(lengths)} mean={mean_len:.1f}")
    print(f"parameters: window={args.window} cutoff={args.cutoff}")

    pair_count = args.n * (args.n - 1) // 2

    # ---- Native full batch (the measured deliverable) ----
    native_result, native_seconds = timed_call(
        pairwise_distances,
        sequences,
        window=args.window,
        cutoff=args.cutoff,
        return_paths=False,
        threads=args.threads,
    )
    native_costs = native_result.costs
    truncated = sum(sum(row) for row in native_result.truncated)
    print(f"\n[NATIVE C] full all-pairs batch: {native_seconds:.3f} s "
          f"({pair_count / native_seconds:,.0f} pairs/s, "
          f"{1000.0 * native_seconds / pair_count:.3f} ms/pair)")
    print(f"[NATIVE C] truncated entries: {truncated}/{args.n * args.n} "
          f"({100.0 * truncated / (args.n * args.n):.1f}% of matrix)")

    sampled = sample_pairs(args.n, args.ref_pairs)

    # ---- Correctness spot check vs NumPy reference on sampled pairs ----
    mismatches = 0
    if HAS_NUMPY and args.check:
        for i, j in sampled:
            np_cost, np_trunc = dtw_pair_numpy(
                sequences[i], sequences[j],
                window=args.window, cutoff=args.cutoff,
            )
            native_cost = native_costs[i][j]
            if math.isinf(np_cost) and math.isinf(native_cost):
                continue
            if math.isnan(np_cost) or math.isnan(native_cost):
                if not (math.isnan(np_cost) and math.isnan(native_cost)):
                    mismatches += 1
                continue
            scale = max(1.0, abs(np_cost), abs(native_cost))
            if abs(np_cost - native_cost) > 1e-9 * scale:
                mismatches += 1
        print(f"[CHECK] native vs NumPy on {len(sampled)} sampled pairs: "
              f"{mismatches} mismatch(es)")
        if mismatches:
            print("WARNING: sampled equivalence check failed; run verify.py")

    # ---- NumPy reference timing on a representative sample ----
    numpy_pair_seconds = []
    if HAS_NUMPY:
        # Warmup one pair to exclude import/cache effects.
        dtw_pair_numpy(sequences[0], sequences[1],
                       window=args.window, cutoff=args.cutoff)
        for i, j in sampled:
            _, elapsed = timed_call(
                dtw_pair_numpy,
                sequences[i], sequences[j],
                window=args.window, cutoff=args.cutoff,
            )
            numpy_pair_seconds.append(elapsed)
        np_median = median(numpy_pair_seconds)
        numpy_full_estimate = np_median * pair_count
        speedup_numpy = numpy_full_estimate / native_seconds
        print(f"\n[NUMPY REF] sample={len(sampled)} pairs "
              f"median={1000.0 * np_median:.2f} ms/pair "
              f"(min={1000.0 * min(numpy_pair_seconds):.2f}, "
              f"max={1000.0 * max(numpy_pair_seconds):.2f})")
        print(f"[NUMPY REF] extrapolated full {pair_count:,} pairs: "
              f"{numpy_full_estimate:.1f} s")
        print(f"[SPEEDUP] native vs NumPy reference (extrapolated): "
              f"{speedup_numpy:,.1f}x")
    else:
        speedup_numpy = None
        print("\n[NUMPY REF] NumPy not installed; skipping NumPy baseline")

    # ---- Pure-Python reference timing on a small sample ----
    py_pairs = sampled[: args.py_pairs]
    py_pair_seconds = []
    for i, j in py_pairs:
        _, elapsed = timed_call(
            dtw_pair_reference,
            sequences[i], sequences[j],
            window=args.window, cutoff=args.cutoff, return_path=False,
        )
        py_pair_seconds.append(elapsed)
    py_median = median(py_pair_seconds)
    py_full_estimate = py_median * pair_count
    speedup_py = py_full_estimate / native_seconds
    print(f"\n[PYTHON REF] sample={len(py_pairs)} pairs "
          f"median={py_median:.3f} s/pair")
    print(f"[PYTHON REF] extrapolated full {pair_count:,} pairs: "
          f"{py_full_estimate:.0f} s ({py_full_estimate / 3600:.1f} h)")
    print(f"[SPEEDUP] native vs pure-Python reference (extrapolated): "
          f"{speedup_py:,.1f}x")

    # ---- Optional real full NumPy run ----
    if args.full_numpy and HAS_NUMPY:
        print("\n[NUMPY REF] running ALL pairs (this may take a while) ...")
        start = time.perf_counter()
        full_matrix = mc_dtw.numpy_ref.pairwise_numpy_reference(
            sequences, window=args.window, cutoff=args.cutoff
        )
        full_seconds = time.perf_counter() - start
        real_speedup = full_seconds / native_seconds
        print(f"[NUMPY REF] full batch elapsed={full_seconds:.1f} s "
              f"-> real measured speedup={real_speedup:,.1f}x")
        max_diff = 0.0
        for i in range(args.n):
            for j in range(i + 1, args.n):
                ref_cost = full_matrix[i][j]
                nat_cost = native_costs[i][j]
                if math.isinf(ref_cost) and math.isinf(nat_cost):
                    continue
                max_diff = max(max_diff, abs(ref_cost - nat_cost))
        print(f"[CHECK] max absolute cost difference on all pairs: {max_diff:.3e}")
        if not args.no_gate:
            if real_speedup < 50.0:
                print(f"GATE FAILED: real NumPy speedup {real_speedup:.1f}x < 50x")
                return 1
            print("GATE PASSED: real full NumPy speedup >= 50x")

    print("\n" + "=" * 72)
    gate_values = []
    if speedup_numpy is not None:
        gate_values.append(("NumPy", speedup_numpy))
    gate_values.append(("pure-Python", speedup_py))
    ok = True
    for label, speedup in gate_values:
        passed = speedup >= 50.0
        ok = ok and passed
        print(f"GATE {'PASS' if passed else 'FAIL'}: "
              f"{label} reference speedup {speedup:,.1f}x (threshold 50x)")
    if mismatches:
        ok = False
        print("GATE FAIL: sampled equivalence mismatches detected")
    print("=" * 72)
    if args.no_gate:
        print("--no-gate set; reporting without assertions")
        return 0
    return 0 if ok else 1


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--n", type=int, default=N_SEQUENCES)
    parser.add_argument("--channels", type=int, default=CHANNELS)
    parser.add_argument("--window", type=int, default=WINDOW)
    parser.add_argument("--cutoff", type=float, default=CUTOFF)
    parser.add_argument("--ref-pairs", type=int, default=24)
    parser.add_argument("--py-pairs", type=int, default=4)
    parser.add_argument("--threads", type=int, default=None)
    parser.add_argument("--full-numpy", action="store_true")
    parser.add_argument("--check", action="store_true", default=True)
    parser.add_argument("--no-check", dest="check", action="store_false")
    parser.add_argument("--no-gate", action="store_true")
    args = parser.parse_args(argv)
    return run(args)


if __name__ == "__main__":
    raise SystemExit(main())
