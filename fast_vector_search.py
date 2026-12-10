"""Convenience top-level alias for the fastknn native vector search module."""

from fastknn import (  # noqa: F401
    IP,
    L2,
    FastKNN,
    VectorIndex,
    Index,
    knn_search,
    topk,
    batch_topk,
    search,
    brute_force_topk,
    benchmark,
    __version__,
)


def fast_topk(base, queries, k=10, metric="ip"):
    return knn_search(base, queries, k=k, metric=metric)


def build_index(base, metric="ip"):
    return FastKNN(base, metric=metric)
