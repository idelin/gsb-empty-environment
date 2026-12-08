"""Alias module for batch pairwise multichannel DTW.

Re-exports the :mod:`mc_dtw` public API for callers that prefer the
``dtw_batch`` module name.
"""
from mc_dtw import (  # noqa: F401
    DTWResult,
    PairwiseResult,
    all_pairs_dtw,
    batch_dtw,
    dtw_distance,
    dtw_pair,
    dtw_path,
    native_available,
    pairwise_costs,
    pairwise_distances,
)

__all__ = [
    "DTWResult",
    "PairwiseResult",
    "all_pairs_dtw",
    "batch_dtw",
    "dtw_distance",
    "dtw_pair",
    "dtw_path",
    "native_available",
    "pairwise_costs",
    "pairwise_distances",
]
