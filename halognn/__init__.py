"""HaloGNN: cross-partition multi-hop subgraph construction, halo
deduplication and numerically aligned message passing on a single CPU host.

The package simulates a distributed, partitioned graph-learning worker
pipeline entirely in PyTorch on one machine:

* :mod:`halognn.graph`      -- directed weighted multigraph container.
* :mod:`halognn.partition`  -- community / round-robin graph partitioning.
* :mod:`halognn.sampler`    -- deterministic multi-hop neighbor sampling.
* :mod:`halognn.halo`       -- set-deduplicated cross-partition halo exchange.
* :mod:`halognn.message`    -- edge-weight normalized message passing.
* :mod:`halognn.engine`     -- distributed trainer + single-replica reference.

All numerical routines are pure PyTorch (CPU) and support float64, which is
used by the acceptance tests so that forward embeddings and backward gradients
match the single-replica full-graph reference to better than 1e-5.
"""

import torch

# Acceptance tests run in float64 to hold the 1e-5 forward/gradient tolerance.
# nn.Module parameters therefore default to float64; float32 callers can call
# torch.set_default_dtype(torch.float32) locally before constructing layers.
torch.set_default_dtype(torch.float64)

from .graph import WeightedDiGraph
from .partition import GraphPartition, partition_graph
from .sampler import SampledSubgraph, multi_hop_sample, sample_edges_into
from .halo import HaloExchange, HaloPlan
from .message import MessagePassingLayer, compute_incoming_norm
from .engine import (
    DistributedTrainer,
    FullGraphReference,
    TrainingOutput,
)

__all__ = [
    "WeightedDiGraph",
    "GraphPartition",
    "partition_graph",
    "SampledSubgraph",
    "multi_hop_sample",
    "sample_edges_into",
    "HaloExchange",
    "HaloPlan",
    "MessagePassingLayer",
    "compute_incoming_norm",
    "DistributedTrainer",
    "FullGraphReference",
    "TrainingOutput",
]
