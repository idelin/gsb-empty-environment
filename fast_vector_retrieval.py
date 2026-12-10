"""Convenience top-level alias for the fastknn native vector retrieval module."""

from fastknn import (  # noqa: F401
    FastKNN,
    VectorIndex,
    knn_search,
    topk,
    batch_topk,
    search,
    brute_force_topk,
    __version__,
)


def retrieve_topk(base, queries, k=10, metric="ip"):
    return knn_search(base, queries, k=k, metric=metric)
