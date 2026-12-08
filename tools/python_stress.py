"""High-volume native-vs-Python equivalence stress check."""

from __future__ import annotations

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

import numpy as np

import waveform_decimator as wd


def main() -> int:
    if not wd.native_available():
        print("native extension unavailable; stress skipped")
        return 0

    rng = np.random.default_rng(987654321)
    trials = int(sys.argv[1]) if len(sys.argv) > 1 else 1000
    for trial in range(trials):
        n = int(rng.integers(0, 500))
        if n == 0:
            t = np.empty(0, dtype=np.float64)
            y = np.empty(0, dtype=np.float64)
        else:
            t = np.cumsum(rng.random(n) * rng.uniform(0.0, 3.0))
            duplicates = rng.random(n) < 0.3
            if n > 1:
                t[1:][duplicates[1:]] = t[:-1][duplicates[1:]]
            y = rng.normal(scale=rng.uniform(0.1, 100.0), size=n)
            if trial % 9 == 0 and n:
                nan_count = int(rng.integers(1, min(n, 20) + 1))
                y[rng.choice(n, size=nan_count, replace=False)] = np.nan

        choice = trial % 6
        if choice == 0:
            tolerance = 0.0
        elif choice == 1:
            tolerance = float(rng.choice([1e-12, 1e-9, 1e-6, 1e-3, 0.1, 1.0]))
        else:
            tolerance = float(rng.random() * 10.0)

        if trial % 17 == 0 and n >= 4:
            step = int(rng.integers(2, 5))
            t_view = t[::step]
            y_view = y[::step]
        else:
            t_view = t
            y_view = y

        native = wd.decimate_indices(t_view, y_view, tolerance, backend="native")
        python = wd.decimate_indices(t_view, y_view, tolerance, backend="python")
        if not np.array_equal(native, python):
            print(f"Mismatch trial={trial} n={len(t_view)} tol={tolerance}")
            print("t=", t_view.tolist())
            print("y=", y_view.tolist())
            print("native=", native.tolist())
            print("python=", python.tolist())
            return 1

    print(f"python stress: {trials} native/python cases OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
