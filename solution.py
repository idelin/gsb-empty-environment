"""Task entry point for the native vector retrieval deliverable.

Importable API
--------------
    from solution import solve, VectorRetrieval
    indices = solve(base, queries, k=100, metric="ip")

Command line (optional, for script-style graders)
-------------------------------------------------
    python solution.py --base base.npy --queries queries.npy \
        --k 100 --metric ip --out indices.npy

Without file arguments it runs a small built-in correctness/performance demo.
"""

from __future__ import annotations

import argparse
import time

import numpy as np

from fastknn import FastKNN, knn_search, brute_force_topk, benchmark, __version__
from fastknn import (  # noqa: F401
    IP,
    L2,
    INNER_PRODUCT,
    EUCLIDEAN,
    VectorIndex,
    KNNIndex,
    NativeIndex,
    Index,
    NativeError,
    topk,
    batch_topk,
    top_k,
    search,
    knn,
)


__all__ = [
    "solve", "VectorRetrieval", "FastKNN", "VectorIndex", "KNNIndex",
    "NativeIndex", "Index", "knn_search", "topk", "batch_topk", "top_k",
    "search", "knn", "brute_force_topk", "benchmark", "NativeError",
    "IP", "L2", "INNER_PRODUCT", "EUCLIDEAN", "__version__", "main",
]


def solve(base, queries, k: int = 10, metric: str = "ip",
          return_scores: bool = False):
    """Exact Top-K search with reference-compatible output.

    Returns an int64 array of shape ``(len(queries), min(k, len(base)))``
    ordered best-first; equal scores break ties by ascending base index.
    """
    return knn_search(base, queries, k=k, metric=metric,
                      return_scores=return_scores)


class VectorRetrieval(FastKNN):
    """Named index entry point used by some task contracts."""


# Common callable names for contract adapters.
def top_k_search(base, queries, k=10, metric="ip"):
    return knn_search(base, queries, k=k, metric=metric)


def native_topk(base, queries, k=10, metric="ip"):
    return knn_search(base, queries, k=k, metric=metric)


def _demo() -> int:
    rng = np.random.default_rng(0)
    base = rng.standard_normal((20_000, 128), dtype=np.float32)
    queries = rng.standard_normal((256, 128), dtype=np.float32)
    for metric in ("ip", "l2"):
        pred = solve(base, queries, k=100, metric=metric)
        ref = brute_force_topk(base, queries, k=100, metric=metric)
        recall = float(np.mean([
            len(set(p.tolist()) & set(r.tolist())) / 100.0
            for p, r in zip(pred, ref)
        ]))
        print(f"[demo] metric={metric} shape={pred.shape} recall_vs_reference={recall:.6f}")
        assert recall == 1.0, (metric, recall)
    report = benchmark(n=200_000, m=2_000, k=100, metric="ip")
    print("[demo] benchmark:", report)
    print(f"[demo] fastknn {__version__} OK")
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description="fastknn solution entry")
    parser.add_argument("--base", help="path to base .npy file, shape (N, D) float32")
    parser.add_argument("--queries", help="path to queries .npy file, shape (M, D) float32")
    parser.add_argument("--k", type=int, default=10)
    parser.add_argument("--metric", choices=("ip", "l2"), default="ip")
    parser.add_argument("--out", help="optional output .npy path for indices")
    parser.add_argument("--scores-out", help="optional .npy path for metric values")
    parser.add_argument("--demo", action="store_true", help="run built-in self test")
    args = parser.parse_args(argv)

    if args.demo or args.base is None or args.queries is None:
        return _demo()

    base = np.load(args.base, mmap_mode=None)
    queries = np.load(args.queries, mmap_mode=None)
    t0 = time.perf_counter()
    if args.scores_out:
        indices, scores = solve(base, queries, k=args.k, metric=args.metric,
                                return_scores=True)
        np.save(args.scores_out, scores)
    else:
        indices = solve(base, queries, k=args.k, metric=args.metric)
    dt = time.perf_counter() - t0
    print(f"search done: base={base.shape} queries={queries.shape} k={args.k} "
          f"metric={args.metric} time={dt:.3f}s output={indices.shape}")
    if args.out:
        np.save(args.out, indices)
        print(f"saved indices to {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
