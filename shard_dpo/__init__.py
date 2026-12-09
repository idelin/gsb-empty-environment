"""CPU-only, shard-aligned direct preference optimization (DPO) building blocks.

The package is deliberately split into pure, importable pieces:

* :mod:`shard_dpo.data`     -- preference batch containers and sharding helpers
* :mod:`shard_dpo.model`    -- tiny policy model plus masked sequence log-probs
* :mod:`shard_dpo.loss`     -- numerically saturated DPO loss
* :mod:`shard_dpo.shard`    -- shard workers, an in-process all-reduce transport
                               and a coordinator that reproduces data-parallel
                               training semantics on a single CPU process

Only :mod:`torch` (CPU build) and the Python standard library are required.
All floating point math is performed in ``torch.float64`` so that a single
unsharded double precision run is the numerical reference.
"""

from .data import PreferenceBatch, build_shards
from .loss import dpo_pair_loss, response_logp_stats
from .model import PolicyLM, freeze_copy
from .reference import run_unsharded_reference
from .shard import Coordinator, ShardWorker, TensorTransport, align_hidden_gradients

__all__ = [
    "PreferenceBatch",
    "build_shards",
    "PolicyLM",
    "freeze_copy",
    "dpo_pair_loss",
    "response_logp_stats",
    "ShardWorker",
    "Coordinator",
    "TensorTransport",
    "align_hidden_gradients",
    "run_unsharded_reference",
]
