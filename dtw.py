"""Top-level convenience alias for the mc_dtw multichannel DTW module.

The canonical package is :mod:`mc_dtw`; this module re-exports its public
API so ``import dtw`` works from a source checkout.
"""
from mc_dtw import (  # noqa: F401
    DTWResult,
    DTWTruncatedError,
    PairwiseResult,
    all_pairs_dtw,
    batch_dtw,
    default_threads,
    dtw,
    dtw_distance,
    dtw_pair,
    dtw_path,
    native_available,
    pairwise_costs,
    pairwise_distances,
)
from mc_dtw import __version__  # noqa: F401

__all__ = [
    "DTWResult",
    "DTWTruncatedError",
    "PairwiseResult",
    "all_pairs_dtw",
    "batch_dtw",
    "default_threads",
    "dtw",
    "dtw_distance",
    "dtw_pair",
    "dtw_path",
    "native_available",
    "pairwise_costs",
    "pairwise_distances",
]
