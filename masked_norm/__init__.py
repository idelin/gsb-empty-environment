"""Mask-aware cross-replica spatial normalization.

Only PyTorch and the Python standard library are used.  The implementation is
CPU-first, although the tensor operations themselves do not require CUDA.
"""

from __future__ import annotations

from .accumulator import (
    MaskedNormAccumulator,
    distributed_masked_batch_norm_accumulated,
    masked_batch_norm_accumulated,
)
from .core import (
    AllReduceReducer,
    MaskedBatchNormResult,
    MaskedBatchNormStats,
    compute_masked_stats,
    distributed_masked_batch_norm,
    make_reducer,
    masked_batch_norm,
    masked_batch_norm_forward,
    masked_batch_norm_with_stats,
    update_running_stats,
)
from .module import (
    DistributedMaskedBatchNorm,
    DistributedMaskedBN2d,
    DistributedMaskedBatchNorm2D,
    DistributedMaskedBatchNorm2dAccumulator,
    DistributedMaskedBatchNorm2d,
    DistributedMaskedNormAccumulator2d,
    MaskedBatchNorm,
    MaskedBN2d,
    MaskedBatchNorm2D,
    MaskedBatchNorm2d,
    MaskedBatchNormAccumulator,
    MaskedBatchNormAccumulator2d,
    MaskedNorm2d,
    MaskedNormalization2d,
    MaskedSyncBatchNorm,
    MaskedSyncBatchNorm2D,
    MaskedSyncBatchNorm2d,
    SyncMaskedBatchNorm,
    SyncMaskedBN2d,
    SyncMaskedBatchNorm2D,
    SyncMaskedBatchNorm2d,
)

__version__ = "0.1.0"


masked_normalize = masked_batch_norm
masked_batch_norm2d = masked_batch_norm
masked_batch_norm_2d = masked_batch_norm
masked_norm = masked_batch_norm
masked_bn = masked_batch_norm
distributed_masked_norm = distributed_masked_batch_norm
distributed_masked_batch_norm2d = distributed_masked_batch_norm
distributed_masked_normalization = distributed_masked_batch_norm
distributed_masked_batch_norm_accumulate = distributed_masked_batch_norm_accumulated
accumulate_masked_batch_norm = masked_batch_norm_accumulated
masked_batch_norm_accumulate = masked_batch_norm_accumulated
accumulated_masked_batch_norm = masked_batch_norm_accumulated
masked_statistics = compute_masked_stats
compute_stats = compute_masked_stats
sync_masked_batch_norm = distributed_masked_batch_norm
sync_masked_batch_norm2d = distributed_masked_batch_norm
masked_sync_batch_norm = distributed_masked_batch_norm
masked_sync_batch_norm2d = distributed_masked_batch_norm


__all__ = [
    "__version__",
    "AllReduceReducer",
    "DistributedMaskedBatchNorm",
    "DistributedMaskedBN2d",
    "DistributedMaskedBatchNorm2D",
    "DistributedMaskedBatchNorm2dAccumulator",
    "DistributedMaskedBatchNorm2d",
    "DistributedMaskedNormAccumulator2d",
    "MaskedBatchNorm",
    "MaskedBN2d",
    "MaskedBatchNorm2D",
    "MaskedBatchNorm2d",
    "MaskedBatchNormAccumulator",
    "MaskedBatchNormAccumulator2d",
    "MaskedBatchNormResult",
    "MaskedBatchNormStats",
    "MaskedNorm2d",
    "MaskedNormAccumulator",
    "MaskedNormalization2d",
    "MaskedSyncBatchNorm",
    "MaskedSyncBatchNorm2D",
    "MaskedSyncBatchNorm2d",
    "SyncMaskedBatchNorm",
    "SyncMaskedBN2d",
    "SyncMaskedBatchNorm2D",
    "SyncMaskedBatchNorm2d",
    "accumulate_masked_batch_norm",
    "accumulated_masked_batch_norm",
    "compute_masked_stats",
    "compute_stats",
    "distributed_masked_batch_norm",
    "distributed_masked_batch_norm_accumulate",
    "distributed_masked_batch_norm2d",
    "distributed_masked_batch_norm_accumulated",
    "distributed_masked_normalization",
    "distributed_masked_norm",
    "make_reducer",
    "masked_batch_norm",
    "masked_batch_norm2d",
    "masked_batch_norm_2d",
    "masked_batch_norm_forward",
    "masked_batch_norm_with_stats",
    "masked_batch_norm_accumulated",
    "masked_bn",
    "masked_batch_norm_accumulate",
    "masked_norm",
    "masked_normalize",
    "masked_statistics",
    "masked_sync_batch_norm",
    "masked_sync_batch_norm2d",
    "sync_masked_batch_norm",
    "sync_masked_batch_norm2d",
    "update_running_stats",
]
