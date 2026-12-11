"""Pure-CPU PyTorch MoCo momentum queue and distributed contrastive helpers.

The public API centers on:

* :class:`MomentumQueue` (aliases include ``DistributedMomentumQueue`` and
  ``MoCoQueue``) for a fixed-size, bulk-updated FIFO.
* :func:`distributed_info_nce_loss` / :class:`DistributedContrastiveLoss`
  for global-batch InfoNCE with correct variable micro-batch weighting.
* :func:`update_momentum_encoder` for one global EMA update.
* :class:`DistributedMoCo` for the full online/momentum/queue wrapper.
"""

from ._distributed import (
    InProcessReplicaGroup,
    all_gather_ordered,
    all_reduce_gradients,
    average_gradients,
    collect_global_tail,
    distributed_ready,
    process_group_info,
)
from .ema import (
    MomentumEncoderUpdater,
    ema_update,
    momentum_update,
    update_momentum_encoder,
)
from .loss import (
    DistributedContrastiveLoss,
    InfoNCELoss,
    MoCoContrastiveLoss,
    MoCoLoss,
    distributed_info_nce_loss,
    distributed_contrastive_loss,
    global_contrastive_loss,
    global_info_nce_loss,
    info_nce_loss,
    moco_contrastive_loss,
    reduce_module_gradients,
    sync_gradients,
)
from .model import DistributedMoCo, MoCo
from .queue import (
    DistributedMoCoQueue,
    DistributedMomentumQueue,
    DistributedQueue,
    FIFOQueue,
    MoCoQueue,
    MomentumQueue,
    NegativeQueue,
    RingQueue,
    make_replica_queues,
)

__all__ = [
    "DistributedContrastiveLoss",
    "DistributedMoCo",
    "DistributedMoCoQueue",
    "DistributedMomentumQueue",
    "DistributedQueue",
    "FIFOQueue",
    "InProcessReplicaGroup",
    "InfoNCELoss",
    "MoCo",
    "MoCoLoss",
    "MoCoContrastiveLoss",
    "MoCoQueue",
    "MomentumEncoderUpdater",
    "MomentumQueue",
    "NegativeQueue",
    "RingQueue",
    "all_gather_ordered",
    "all_reduce_gradients",
    "average_gradients",
    "collect_global_tail",
    "distributed_info_nce_loss",
    "distributed_contrastive_loss",
    "global_contrastive_loss",
    "distributed_ready",
    "ema_update",
    "global_info_nce_loss",
    "info_nce_loss",
    "make_replica_queues",
    "moco_contrastive_loss",
    "momentum_update",
    "process_group_info",
    "reduce_module_gradients",
    "sync_gradients",
    "update_momentum_encoder",
]

__version__ = "0.1.0"
