"""Compare the native core against a list-backed pure-Python reference."""

from __future__ import annotations

import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

import numpy as np

from benchmarks.benchmark import make_data
import waveform_decimator as wd


def main() -> int:
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 5_000_000
    mode = sys.argv[2] if len(sys.argv) > 2 else "smooth"
    timestamps, values, tolerance = make_data(mode, n)

    timestamp_list = timestamps.tolist()
    value_list = values.tolist()

    start = time.perf_counter()
    python_indices = wd.reference_decimate_indices(
        timestamp_list, value_list, tolerance)
    python_seconds = time.perf_counter() - start

    start = time.perf_counter()
    native_indices = wd.decimate_indices(
        timestamps, values, tolerance, backend="native")
    native_seconds = time.perf_counter() - start

    np.testing.assert_array_equal(python_indices, native_indices)
    print(f"mode={mode} n={n} tol={tolerance:g} selected={len(native_indices)}")
    print(f"python_list={python_seconds:.3f}s native={native_seconds:.4f}s "
          f"speedup={python_seconds / native_seconds:.1f}x")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
