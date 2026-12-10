"""Convenience top-level alias module (``fast_knn``)."""

from fastknn import (  # noqa: F401
    IP,
    L2,
    FastKNN,
    KNNIndex,
    NativeIndex,
    knn_search,
    topk,
    batch_topk,
    knn,
    search,
    brute_force_topk,
    __version__,
)


def knn_search_fast(base, queries, k=10, metric="ip"):
    return knn_search(base, queries, k=k, metric=metric)
