"""大批量中等规模矩阵压测：批量求解 vs 循环逐个求解。

运行：python benchmarks/benchmark.py [--batch 512] [--n 96] [--workers 1 4]
"""

from __future__ import annotations

import argparse
import time

import numpy as np

from sciml_batch_solve import solve_batch


def _make_batch(B, n, seed=0):
    rng = np.random.default_rng(seed)
    A = rng.standard_normal((B, n, n)) + n * np.eye(n)[None, :, :]
    b = rng.standard_normal((B, n))
    return A, b


def _time(fn, repeats=3):
    best = np.inf
    for _ in range(repeats):
        t0 = time.perf_counter()
        fn()
        best = min(best, time.perf_counter() - t0)
    return best


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--batch", type=int, default=512)
    parser.add_argument("--n", type=int, default=96)
    parser.add_argument("--workers", type=int, nargs="+", default=[1, 4])
    parser.add_argument("--repeats", type=int, default=3)
    args = parser.parse_args()

    A, b = _make_batch(args.batch, args.n)

    def run_loop():
        return np.stack([np.linalg.solve(A[i], b[i]) for i in range(args.batch)])

    t_loop = _time(run_loop, args.repeats)
    print(f"循环逐个求解         : {t_loop * 1e3:9.2f} ms  (baseline 1.00x)")

    x_ref = run_loop()
    for w in args.workers:
        t_batch = _time(lambda: solve_batch(A, b, workers=w), args.repeats)
        x = solve_batch(A, b, workers=w)
        err = np.max(np.abs(x - x_ref) / np.maximum(np.abs(x_ref), 1e-30))
        print(
            f"批量求解 workers={w}  : {t_batch * 1e3:9.2f} ms  "
            f"(speedup {t_loop / t_batch:5.2f}x, max rel err vs loop {err:.2e})"
        )


if __name__ == "__main__":
    main()
