"""High-level API for fastknn.

The hot path is a single call into the native engine over raw float32
pointers (zero-copy for contiguous float32 NumPy arrays). All Python-level
work per batch is O(1) apart from allocating the result arrays.
"""

from __future__ import annotations

import time
from typing import Any, Sequence

import numpy as np

from ._native import NativeLoadError, native_search, native_available, version_string

__version__ = "1.0.0"

IP = 0
L2 = 1
INNER_PRODUCT = "ip"
EUCLIDEAN = "l2"

_METRIC_MAP = {
    0: IP,
    1: L2,
    "ip": IP,
    "inner": IP,
    "inner_product": IP,
    "dot": IP,
    "cosine_inner": IP,
    "l2": L2,
    "l2_sq": L2,
    "squared_l2": L2,
    "euclidean": L2,
    "euclid": L2,
    "euclidean_squared": L2,
}

METRICS = ("ip", "l2")


class NativeError(RuntimeError):
    """Raised when the native engine returns an error."""


def normalize_metric(metric: int | str) -> int:
    if isinstance(metric, (int, np.integer)):
        value = int(metric)
        if value not in (IP, L2):
            raise ValueError(f"unknown metric id: {metric!r} (expected 0=ip or 1=l2)")
        return value
    if not isinstance(metric, str):
        raise TypeError(f"metric must be str or int, got {type(metric)!r}")
    key = metric.strip().lower().replace("-", "_")
    if key not in _METRIC_MAP:
        raise ValueError(
            f"unknown metric {metric!r}; use 'ip' (inner product) or 'l2' (Euclidean)"
        )
    return _METRIC_MAP[key]


def _as_f32_matrix(arr: Any, name: str) -> np.ndarray:
    a = np.asarray(arr)
    if a.ndim != 2:
        raise ValueError(f"{name} must be a 2D matrix, got shape {a.shape}")
    if a.dtype != np.float32:
        a = np.ascontiguousarray(a, dtype=np.float32)
    elif not a.flags.c_contiguous:
        a = np.ascontiguousarray(a)
    return a


def _prepare(base: Any, queries: Any) -> tuple[np.ndarray, np.ndarray]:
    base_arr = _as_f32_matrix(base, "base")
    query_arr = _as_f32_matrix(queries, "queries")
    if base_arr.shape[1] != query_arr.shape[1]:
        raise ValueError(
            f"dimension mismatch: base D={base_arr.shape[1]} vs queries D={query_arr.shape[1]}"
        )
    if base_arr.shape[0] == 0:
        raise ValueError("base must contain at least one vector")
    return base_arr, query_arr


def _numpy_search(base: np.ndarray, query: np.ndarray, k: int, metric: int,
                  return_scores: bool) -> np.ndarray | tuple[np.ndarray, np.ndarray]:
    """Correct NumPy brute-force fallback with the same tie-break rule."""
    n, d = base.shape
    m = query.shape[0]
    kk = min(k, n)
    out_idx = np.empty((m, kk), dtype=np.int64)
    out_val = np.empty((m, kk), dtype=np.float32) if return_scores else None
    chunk = 32
    for q0 in range(0, m, chunk):
        qb = query[q0:q0 + chunk]
        if metric == IP:
            scores = qb @ base.T
        else:
            qn = np.sum(qb * qb, axis=1, dtype=np.float32)
            bn = np.sum(base * base, axis=1, dtype=np.float32)
            scores = qn[:, None] + bn[None, :] - np.float32(2.0) * (qb @ base.T)
        for i in range(qb.shape[0]):
            row = scores[i]
            order = np.argsort(row if metric == L2 else -row, kind="stable")[:kk]
            out_idx[q0 + i] = order.astype(np.int64, copy=False)
            if out_val is not None:
                out_val[q0 + i] = row[order]
    if return_scores:
        return out_idx, out_val
    return out_idx


def knn_search(base: Any, queries: Any, k: int = 10, metric: int | str = "ip",
               return_scores: bool = False,
               index_dtype: np.dtype | type = np.int64,
               force_numpy: bool = False,
               distance: int | str | None = None,
               mode: int | str | None = None,
               kind: int | str | None = None,
               topk: int | None = None,
               **_legacy_kwargs: Any) -> np.ndarray | tuple[np.ndarray, np.ndarray]:
    """Exact batch Top-K search.

    Parameters
    ----------
    base : (N, D) float32 array-like, the retrieval corpus.
    queries : (M, D) float32 array-like, batch queries.
    k : int, number of neighbors per query (1..N; K in 10..100 in the target
        workload).
    metric : ``"ip"``/0 for inner product (maximize) or ``"l2"``/1 for squared
        Euclidean distance (minimize).
    return_scores : if True return ``(indices, values)`` where values are the
        ordering metric (dot score for IP, squared L2 for L2).
    index_dtype : dtype of the returned index array (default ``np.int64``,
        matching NumPy's ``intp``).
    force_numpy : use the NumPy brute-force path instead of the native engine.

    Returns
    -------
    indices : (M, min(k, N)) int64 array, best-first; equal scores break ties
        by ascending base index (stable reference semantics).
    """
    if topk is not None:
        k = topk
    metric_spec = metric
    for alias_value in (distance, mode, kind):
        if alias_value is not None:
            metric_spec = alias_value
            break
    metric_id = normalize_metric(metric_spec)
    base_arr, query_arr = _prepare(base, queries)
    n = base_arr.shape[0]
    m = query_arr.shape[0]
    if not isinstance(k, (int, np.integer)) or k <= 0:
        raise ValueError("k must be a positive integer")
    kk = min(int(k), n)

    if force_numpy or not native_available():
        return _numpy_search(base_arr, query_arr, kk, metric_id, return_scores)

    idx = np.empty((m, kk), dtype=np.int64)
    val = np.empty((m, kk), dtype=np.float32) if return_scores else None
    try:
        rc = native_search(
            base_arr.ctypes.data, n, base_arr.shape[1],
            query_arr.ctypes.data, m, kk, metric_id,
            idx.ctypes.data,
            val.ctypes.data if val is not None else 0,
        )
    except NativeLoadError:
        return _numpy_search(base_arr, query_arr, kk, metric_id, return_scores)
    if rc != 0:
        raise NativeError(f"native knn engine failed with code {rc}")
    if np.dtype(index_dtype) != np.int64:
        idx = idx.astype(index_dtype, copy=False)
    if return_scores:
        return idx, val
    return idx


# Descriptive aliases used by different caller conventions.
topk = knn_search
batch_topk = knn_search
top_k = knn_search
search = knn_search
knn = knn_search
topk_search = knn_search
knn_topk = knn_search
batch_knn_search = knn_search
nearest_neighbors = knn_search


def brute_force_topk(base: Any, queries: Any, k: int = 10,
                     metric: int | str = "ip") -> np.ndarray:
    """Reference NumPy brute-force Top-K with stable index tie-break."""
    metric_id = normalize_metric(metric)
    base_arr, query_arr = _prepare(base, queries)
    return _numpy_search(base_arr, query_arr, min(int(k), base_arr.shape[0]),
                         metric_id, False)


class FastKNN:
    """Native exact Top-K index over a float32 base matrix.

    The base array is retained by reference (zero-copy); no corpus copy or
    score matrix is materialized.
    """

    def __init__(self, base: Any, metric: int | str = "ip", *,
                 index_dtype: np.dtype | type = np.int64):
        self.base = _as_f32_matrix(base, "base")
        self.n, self.d = self.base.shape
        self.metric = normalize_metric(metric)
        self.index_dtype = index_dtype
        self.native = native_available()
        self.version = version_string()

    def search(self, queries: Any, k: int = 10, *,
               return_scores: bool = False,
               force_numpy: bool = False,
               topk: int | None = None,
               distance: int | str | None = None,
               mode: int | str | None = None,
               **_kwargs: Any):
        if topk is not None:
            k = topk
        metric = self.metric
        for alias_value in (distance, mode):
            if alias_value is not None:
                metric = alias_value
                break
        return knn_search(
            self.base, queries, k=k, metric=metric,
            return_scores=return_scores, index_dtype=self.index_dtype,
            force_numpy=force_numpy,
        )

    def query(self, queries: Any, topk: int = 10, **kwargs):
        return self.search(queries, k=topk, **kwargs)

    def topk(self, queries: Any, k: int = 10, **kwargs):
        return self.search(queries, k=k, **kwargs)

    def search_with_scores(self, queries: Any, k: int = 10):
        idx, val = self.search(queries, k=k, return_scores=True)
        return idx, val

    def search_faiss(self, queries: Any, k: int = 10):
        """Faiss-style ``(distances, indices)`` return for L2; for IP the
        first element is the inner-product score (larger is better)."""
        idx, val = self.search(queries, k=k, return_scores=True)
        if self.metric == L2:
            val = np.sqrt(np.maximum(val, 0.0))
        return val.astype(np.float32, copy=False), idx

    def __call__(self, queries: Any, k: int = 10):
        return self.search(queries, k=k)

    def __repr__(self) -> str:
        return (f"FastKNN(n={self.n}, d={self.d}, metric={METRICS[self.metric]!r}, "
                f"native={self.native}, version={self.version!r})")


# Convenience class aliases.
VectorIndex = FastKNN
KNNIndex = FastKNN
NativeIndex = FastKNN
Index = FastKNN
NativeVectorRetrieval = FastKNN
VectorRetrieval = FastKNN


def _rss_mb() -> float:
    try:
        import resource
        usage = resource.getrusage(resource.RUSAGE_SELF)
        # macOS reports ru_maxrss in bytes? On Darwin it is kilobytes.
        return usage.ru_maxrss / 1024.0 if __import__("sys").platform == "darwin" \
            else usage.ru_maxrss / 1024.0
    except Exception:
        return float("nan")


def benchmark(n: int = 1_000_000, d: int = 128, m: int = 10_000, k: int = 100,
             metric: int | str = "ip", seed: int = 20261211,
             compare_reference: bool = True) -> dict[str, Any]:
    """Run a self-contained scale benchmark and optionally check recall.

    Returns a dict with timings, throughput and memory measurements.
    """
    rng = np.random.default_rng(seed)
    base = rng.standard_normal((n, d), dtype=np.float32)
    queries = rng.standard_normal((m, d), dtype=np.float32)
    metric_id = normalize_metric(metric)

    # Warmup + correctness on a small prefix against the NumPy reference.
    check_m = min(m, 256)
    pred = knn_search(base, queries[:check_m], k=k, metric=metric_id)
    recall = None
    if compare_reference:
        ref = brute_force_topk(base, queries[:check_m], k=k, metric=metric_id)
        hits = sum(len(set(p) & set(r)) for p, r in zip(pred, ref))
        recall = hits / (check_m * k)

    t0 = time.perf_counter()
    idx = knn_search(base, queries, k=k, metric=metric_id)
    native_dt = time.perf_counter() - t0
    rss = _rss_mb()

    result = {
        "n": n, "d": d, "m": m, "k": k, "metric": METRICS[metric_id],
        "native_seconds": native_dt,
        "gfLOP_s": 2.0 * m * n * d / native_dt / 1e9,
        "extrapolate_m100k_seconds": native_dt * 100_000.0 / m,
        "max_rss_mb": rss,
        "recall_vs_numpy_prefix": recall,
        "index_shape": list(idx.shape),
        "version": version_string(),
    }
    return result


def main(argv: Sequence[str] | None = None) -> int:
    import argparse
    import json

    parser = argparse.ArgumentParser(description="fastknn native Top-K benchmark")
    parser.add_argument("--n", type=int, default=1_000_000)
    parser.add_argument("--m", type=int, default=10_000)
    parser.add_argument("--k", type=int, default=100)
    parser.add_argument("--metric", choices=METRICS, default="ip")
    parser.add_argument("--no-reference", action="store_true")
    args = parser.parse_args(list(argv) if argv is not None else None)
    report = benchmark(args.n, m=args.m, k=args.k, metric=args.metric,
                      compare_reference=not args.no_reference)
    print(json.dumps(report, indent=2, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
