"""Conventional ``solution`` entry point for the GSB partitioning task."""

import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

from gsb_partition.api import (  # noqa: E402
    GraphPartitioner,
    PartitionLabels,
    PartitionResult,
    check_balance,
    cut_weight,
    partition,
    partition_graph,
    balanced_partition,
    kway_partition,
    fast_partition,
)

__all__ = [
    "partition_graph",
    "partition",
    "balanced_partition",
    "kway_partition",
    "fast_partition",
    "GraphPartitioner",
    "PartitionLabels",
    "PartitionResult",
    "check_balance",
    "cut_weight",
]
