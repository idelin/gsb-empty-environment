"""Concise compatibility entry point for :mod:`streaming_robust_mad`."""

from __future__ import annotations

from streaming_robust_mad import *  # noqa: F401,F403
from streaming_robust_mad import (
    NORMAL_MAD_CONSISTENCY_FACTOR,
    RobustEstimate,
    StreamingRobustMAD,
    StreamingMAD,
    WeightedRobustMAD,
    WeightedMAD,
    WeightedRobustStatistics,
    RobustMAD,
    merge_streams,
    median,
    mad,
    robust_statistics,
    weighted_mad,
    weighted_median,
)

__all__ = [
    "NORMAL_MAD_CONSISTENCY_FACTOR",
    "RobustEstimate",
    "StreamingRobustMAD",
    "StreamingMAD",
    "WeightedRobustMAD",
    "WeightedMAD",
    "WeightedRobustStatistics",
    "RobustMAD",
    "merge_streams",
    "median",
    "mad",
    "robust_statistics",
    "weighted_mad",
    "weighted_median",
]
