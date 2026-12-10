"""Alias module exposing the native balanced partitioner API."""

import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

from gsb_partition.api import (  # noqa: E402
    partition_graph,
    partition,
    balanced_partition,
    kway_partition,
    fast_partition,
    GraphPartitioner,
    PartitionLabels,
    check_balance,
    cut_weight,
)

__all__ = [
    "partition_graph",
    "partition",
    "balanced_partition",
    "kway_partition",
    "fast_partition",
    "GraphPartitioner",
    "PartitionLabels",
    "check_balance",
    "cut_weight",
]
