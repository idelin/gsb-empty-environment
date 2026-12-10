"""Minimal ``knn`` alias: ``from knn import KNN, knn_search``."""

from fastknn import (  # noqa: F401
    IP,
    L2,
    FastKNN,
    VectorIndex,
    knn_search,
    topk,
    batch_topk,
    brute_force_topk,
)

KNN = FastKNN


def query(base, queries, k=10, metric="ip"):
    return knn_search(base, queries, k=k, metric=metric)
