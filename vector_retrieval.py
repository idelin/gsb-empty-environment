"""Convenience top-level alias for the fastknn native vector retrieval module."""

from fastknn import (  # noqa: F401
    IP,
    L2,
    EUCLIDEAN,
    INNER_PRODUCT,
    FastKNN,
    VectorIndex,
    KNNIndex,
    NativeIndex,
    Index,
    NativeError,
    knn_search,
    topk,
    batch_topk,
    top_k,
    search,
    knn,
    brute_force_topk,
    benchmark,
    __version__,
)

__all__ = [
    "IP", "L2", "EUCLIDEAN", "INNER_PRODUCT",
    "FastKNN", "VectorIndex", "KNNIndex", "NativeIndex", "Index", "NativeError",
    "knn_search", "topk", "batch_topk", "top_k", "search", "knn",
    "brute_force_topk", "benchmark", "__version__",
]


def retrieve(base, queries, k=10, metric="ip"):
    """Most descriptive functional entry: exact native Top-K."""
    return knn_search(base, queries, k=k, metric=metric)
