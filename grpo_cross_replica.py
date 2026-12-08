"""Compatibility import path for the cross-replica GRPO module."""

from grpo import *  # noqa: F401,F403
from grpo import (  # noqa: F401
    GRPOConfig,
    GRPOResult,
    GRPOShard,
    CrossReplicaGRPO,
    CrossReplicaGRPOLoss,
    VocabChunk,
    chunked_token_log_probs,
    cross_replica_grpo_loss,
    compute_group_advantages,
)

__all__ = [name for name in dir() if not name.startswith("_")]
