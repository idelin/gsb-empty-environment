#!/usr/bin/env python3
"""Reproducible benchmark for waveform_decimator.

Example:
    python benchmarks/benchmark.py --mode sensor --reference

The native run uses the compiled C extension.  ``--reference`` also runs the
independent pure-Python implementation and checks exact index equality.
"""

from __future__ import annotations

import argparse
import resource
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

import numpy as np

import waveform_decimator as wd


def make_data(mode: str, n: int) -> tuple[np.ndarray, np.ndarray, float]:
    index = np.arange(n, dtype=np.float64)
    if mode == "smooth":
        timestamps = index * 0.001
        phase = index / n
        values = np.sin(phase * (2.0 * np.pi) * 120.0)
        return timestamps, values, 1e-3
    if mode == "sensor":
        timestamps = index
        values = (
            10.0 * np.sin(index / 5000.0)
            + 0.2 * np.sin(index / 137.0)
            + 0.01 * np.random.default_rng(1).normal(size=n)
        )
        return timestamps, values, 0.01
    if mode == "complex":
        timestamps = index
        values = (
            np.sin(index / 47.0)
            + 0.35 * np.sin(index / 7.3)
            + 0.02 * np.sin(index / 1.7)
        )
        return timestamps, values, 0.02
    if mode == "sawtooth":
        timestamps = index
        values = (index % 1000.0) / 1000.0
        return timestamps, values, 0.01
    if mode == "collinear":
        timestamps = index
        values = 0.5 * index + 1.0
        return timestamps, values, 0.0
    raise ValueError(f"unknown mode {mode}")


def timed_call(function, *args, repeats: int = 1, **kwargs):
    best = float("inf")
    result = None
    for _ in range(repeats):
        start = time.perf_counter()
        result = function(*args, **kwargs)
        elapsed = time.perf_counter() - start
        best = min(best, elapsed)
    return best, result


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--n", type=int, default=5_000_000)
    parser.add_argument("--mode", choices=[
        "smooth", "sensor", "complex", "sawtooth", "collinear"],
        default="sensor")
    parser.add_argument("--tolerance", type=float, default=None)
    parser.add_argument("--reference", action="store_true")
    parser.add_argument("--repeat", type=int, default=1)
    args = parser.parse_args()

    timestamps, values, default_tolerance = make_data(args.mode, args.n)
    tolerance = default_tolerance if args.tolerance is None else args.tolerance
    backend = "native" if wd.native_available() else "auto"

    print(f"python={sys.version.split()[0]} numpy={np.__version__} "
          f"native={wd.native_available()} backend={backend}")
    print(f"mode={args.mode} n={args.n} tolerance={tolerance:g} "
          f"input_bytes={timestamps.nbytes + values.nbytes}")

    native_seconds, indices = timed_call(
        wd.decimate_indices, timestamps, values, tolerance,
        backend=backend, repeats=args.repeat)
    rss = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    rss_unit = "bytes" if sys.platform == "darwin" else "KiB"
    print(f"native: {native_seconds:.4f}s selected={len(indices)} "
          f"throughput={args.n / native_seconds / 1e6:.2f}M points/s "
          f"max_rss={rss} {rss_unit}")
    print(f"first_indices={indices[:10].tolist()}")

    if args.reference:
        reference_seconds, reference_indices = timed_call(
            wd.reference_decimate_indices, timestamps, values, tolerance)
        np.testing.assert_array_equal(indices, reference_indices)
        speedup = reference_seconds / native_seconds
        print(f"python_reference: {reference_seconds:.4f}s "
              f"selected={len(reference_indices)}")
        print(f"speedup_vs_python_reference={speedup:.2f}x")
        if speedup < 35.0:
            print("WARNING: 35x target not reached for this workload")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
