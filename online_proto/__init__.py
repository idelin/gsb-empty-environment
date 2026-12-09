"""Cross-replica online prototype marginal-balanced assignment.

CPU-only package built on top of PyTorch and the Python standard library.
The package never gathers the per-replica feature or similarity matrices;
all cross-replica traffic is limited to marginal vectors of prototype width
``K`` (and a handful of scalars), so per-replica peak memory stays linear in
the number of *local* samples and prototypes.
"""

from .comm import VirtualComm
from .runner import DistributedRun, ReplicaOutput, make_splits, run_distributed
from .sinkhorn import (
    all_reduce_max,
    cross_replica_loss,
    local_similarity,
    online_proto_assignment,
)
from .reference import reference_assignment, reference_loss

__all__ = [
    "VirtualComm",
    "DistributedRun",
    "ReplicaOutput",
    "make_splits",
    "run_distributed",
    "all_reduce_max",
    "cross_replica_loss",
    "local_similarity",
    "online_proto_assignment",
    "reference_assignment",
    "reference_loss",
]
