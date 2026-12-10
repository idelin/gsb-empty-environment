"""Minimal ``retrieval`` alias module."""

from fastknn import (  # noqa: F401
    FastKNN,
    VectorIndex,
    knn_search,
    topk,
    batch_topk,
    brute_force_topk,
)


def retrieve(base, queries, k=10, metric="ip"):
    return knn_search(base, queries, k=k, metric=metric)
