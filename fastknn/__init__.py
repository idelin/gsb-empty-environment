"""fastknn — exact high-performance native Top-K retrieval for float32 vectors.

Public entry points
-------------------
Functional:
    knn_search(base, queries, k, metric="ip") -> int64 indices (m, k)
    topk(...) / batch_topk(...) / search(...) are aliases.

Object oriented:
    index = FastKNN(base, metric="ip")
    indices = index.search(queries, k=10)
    indices, scores = index.search(queries, k=10, return_scores=True)

The native engine is a small C11/NEON + Apple Accelerate shared library
loaded through ctypes (no compiler required at import time when the bundled
library is present). A NumPy brute-force fallback keeps the API usable if the
native library cannot be loaded.
"""

from .api import (
    IP,
    L2,
    INNER_PRODUCT,
    EUCLIDEAN,
    METRICS,
    FastKNN,
    VectorIndex,
    KNNIndex,
    NativeIndex,
    Index,
    NativeVectorRetrieval,
    VectorRetrieval,
    knn_search,
    topk,
    batch_topk,
    search,
    top_k,
    topk_search,
    knn_topk,
    batch_knn_search,
    nearest_neighbors,
    brute_force_topk,
    benchmark,
    NativeError,
    __version__,
)

__all__ = [
    "IP", "L2", "INNER_PRODUCT", "EUCLIDEAN", "METRICS",
    "FastKNN", "VectorIndex", "KNNIndex", "NativeIndex", "Index",
    "NativeVectorRetrieval", "VectorRetrieval",
    "knn_search", "topk", "batch_topk", "search", "top_k",
    "topk_search", "knn_topk", "batch_knn_search", "nearest_neighbors",
    "brute_force_topk", "benchmark", "NativeError", "__version__",
]
