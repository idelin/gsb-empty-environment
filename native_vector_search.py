"""Alias module for the native vector search contract."""

from fastknn import (  # noqa: F401
    IP,
    L2,
    FastKNN,
    VectorIndex,
    NativeIndex,
    knn_search,
    topk,
    batch_topk,
    search,
    brute_force_topk,
    __version__,
)


def native_search(base, queries, k=10, metric="ip"):
    return knn_search(base, queries, k=k, metric=metric)


def create_index(base, metric="ip"):
    return FastKNN(base, metric=metric)
