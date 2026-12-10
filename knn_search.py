"""Alias module exposing the canonical ``knn_search`` entry."""

from fastknn import (  # noqa: F401
    knn_search,
    topk,
    batch_topk,
    FastKNN,
    VectorIndex,
    brute_force_topk,
)

__all__ = ["knn_search", "topk", "batch_topk", "FastKNN", "VectorIndex", "brute_force_topk"]
