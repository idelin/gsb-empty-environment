"""Alias module for the ``native_vector_retrieval`` contract name."""

from fastknn import (  # noqa: F401
    FastKNN,
    NativeVectorRetrieval,
    VectorRetrieval,
    VectorIndex,
    knn_search,
    topk,
    batch_topk,
    search,
    brute_force_topk,
    __version__,
)


def native_vector_retrieval(base, queries, k=10, metric="ip"):
    return knn_search(base, queries, k=k, metric=metric)
