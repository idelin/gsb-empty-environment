"""gsb_partition - native high-performance balanced K-way graph partitioning.

Public entry point: :func:`partition_graph` (with many aliases for
compatibility with different host harness conventions).
"""

from .api import (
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
    __version__,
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
    "__version__",
]

__version__ = "1.0.0"
