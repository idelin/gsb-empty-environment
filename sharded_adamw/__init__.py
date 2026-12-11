"""Pure-CPU PyTorch sharded AdamW with global clipping and loss scaling."""

from .communication import (
    Collective,
    LocalCollective,
    LocalCollectiveGroup,
    NullCollective,
    TorchDistributedCollective,
    make_collective,
)
from .grad_scaler import DynamicLossScaler, GradScaler
from .optimizer import (
    DistributedShardedAdamW,
    ShardedAdamW,
    assign_parameter_shards,
)

__all__ = [
    "Collective",
    "DistributedShardedAdamW",
    "DynamicLossScaler",
    "GradScaler",
    "LocalCollective",
    "LocalCollectiveGroup",
    "NullCollective",
    "ShardedAdamW",
    "TorchDistributedCollective",
    "assign_parameter_shards",
    "make_collective",
]

__version__ = "0.1.0"
