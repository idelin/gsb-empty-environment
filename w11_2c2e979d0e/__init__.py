"""Package matching the project name in pyproject.toml (w11-2c2e979d0e).

Re-exports the same native partitioning API so harnesses that install the
project and import the normalized distribution name keep working.
"""

import os
import sys

_PARENT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if _PARENT not in sys.path:
    sys.path.insert(0, _PARENT)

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
