"""nn.Module wrappers for masked spatial normalization."""

from __future__ import annotations

from typing import Any, Callable, Optional

import torch
from torch import Tensor
from torch import nn

from .accumulator import MaskedNormAccumulator
from .core import MaskedBatchNormResult, masked_batch_norm


class MaskedBatchNorm2d(nn.Module):
    """Mask-aware per-channel spatial BatchNorm for 4-D feature maps.

    The public argument layout follows ``torch.nn.BatchNorm2d``.  A second
    ``mask`` argument controls which pixels participate.  Pass a list of
    in-process shards as ``input`` (or use :meth:`forward_distributed`) to
    form statistics across replicas without concatenating their tensors.
    """

    def __init__(
        self,
        num_features: int,
        eps: float = 1e-5,
        momentum: Optional[float] = 0.1,
        affine: bool = True,
        track_running_stats: bool = True,
        device: Any = None,
        dtype: Any = None,
        world_size: Optional[int] = None,
        num_replicas: Optional[int] = None,
        rank: Optional[int] = None,
        *,
        process_group: Any = None,
        group: Any = None,
        all_reduce: Optional[Callable[[Tensor], Optional[Tensor]]] = None,
    ) -> None:
        super().__init__()
        if num_features <= 0:
            raise ValueError("num_features must be positive")
        self.num_features = int(num_features)
        self.eps = float(eps)
        self.momentum = momentum
        self.affine = bool(affine)
        self.track_running_stats = bool(track_running_stats)
        self.process_group = process_group if process_group is not None else group
        self.all_reduce = all_reduce
        self.world_size = world_size if world_size is not None else num_replicas
        self.rank = rank

        factory_kwargs = {"device": device, "dtype": dtype}
        if self.affine:
            self.weight = nn.Parameter(torch.ones(num_features, **factory_kwargs))
            self.bias = nn.Parameter(torch.zeros(num_features, **factory_kwargs))
        else:
            self.register_parameter("weight", None)
            self.register_parameter("bias", None)

        if self.track_running_stats:
            self.register_buffer(
                "running_mean", torch.zeros(num_features, **factory_kwargs)
            )
            self.register_buffer(
                "running_var", torch.ones(num_features, **factory_kwargs)
            )
            self.register_buffer(
                "num_batches_tracked",
                torch.tensor(0, dtype=torch.long, device=device),
            )
        else:
            self.register_buffer("running_mean", None)
            self.register_buffer("running_var", None)
            self.register_buffer("num_batches_tracked", None)

        self.last_stats = None
        self._reset_parameters()

    def _reset_parameters(self) -> None:
        if self.affine:
            nn.init.ones_(self.weight)
            nn.init.zeros_(self.bias)

    def reset_running_stats(self) -> None:
        if not self.track_running_stats:
            return
        with torch.no_grad():
            self.running_mean.zero_()
            self.running_var.fill_(1.0)
            self.num_batches_tracked.zero_()

    def reset_parameters(self) -> None:
        self.reset_running_stats()
        self._reset_parameters()

    def extra_repr(self) -> str:
        return (
            f"{self.num_features}, eps={self.eps}, momentum={self.momentum}, "
            f"affine={self.affine}, track_running_stats={self.track_running_stats}"
        )

    def forward(
        self,
        input: Any = None,
        mask: Any = None,
        *,
        masks: Any = None,
        replica_inputs: Any = None,
        replica_masks: Any = None,
        process_group: Any = None,
        group: Any = None,
        world_size: Optional[int] = None,
        num_replicas: Optional[int] = None,
        rank: Optional[int] = None,
        all_reduce: Optional[Callable[[Tensor], Optional[Tensor]]] = None,
        return_stats: bool = False,
        return_running_stats: Optional[bool] = None,
    ) -> Any:
        if masks is not None:
            if mask is not None:
                raise ValueError("provide only one of mask and masks")
            mask = masks
        if replica_inputs is not None:
            inputs = replica_inputs
            masks = replica_masks
        else:
            inputs = input
            masks = mask
        if inputs is None:
            raise ValueError("input or replica_inputs must be provided")
        if process_group is None and group is not None:
            process_group = group
        if return_running_stats is not None:
            return_stats = bool(return_running_stats)

        result: MaskedBatchNormResult = masked_batch_norm(
            inputs,
            masks,
            weight=self.weight if self.affine else None,
            bias=self.bias if self.affine else None,
            running_mean=self.running_mean if self.track_running_stats else None,
            running_var=self.running_var if self.track_running_stats else None,
            eps=self.eps,
            momentum=self.momentum,
            training=self.training,
            process_group=(
                self.process_group if process_group is None else process_group
            ),
            all_reduce=self.all_reduce if all_reduce is None else all_reduce,
            world_size=world_size if world_size is not None else self.world_size,
            num_replicas=num_replicas,
            rank=rank if rank is not None else self.rank,
            update_running_stats=self.track_running_stats,
            num_batches_tracked=self.num_batches_tracked,
            return_stats=True,
        )
        self.last_stats = result.stats
        return result if return_stats else result.output

    def forward_distributed(
        self,
        replica_inputs: Any,
        replica_masks: Any = None,
        *,
        return_stats: bool = False,
        process_group: Any = None,
        all_reduce: Optional[Callable[[Tensor], Optional[Tensor]]] = None,
    ) -> Any:
        return self.forward(
            replica_inputs=replica_inputs,
            replica_masks=replica_masks,
            return_stats=return_stats,
            process_group=process_group,
            all_reduce=all_reduce,
        )

    forward_replicas = forward_distributed


class MaskedBatchNormAccumulator2d(nn.Module):
    """Module-owning microbatch accumulator with BatchNorm-style buffers."""

    def __init__(
        self,
        num_features: int,
        eps: float = 1e-5,
        momentum: Optional[float] = 0.1,
        affine: bool = True,
        track_running_stats: bool = True,
        device: Any = None,
        dtype: Any = None,
        world_size: Optional[int] = None,
        num_replicas: Optional[int] = None,
        rank: Optional[int] = None,
        *,
        process_group: Any = None,
        group: Any = None,
        all_reduce: Optional[Callable[[Tensor], Optional[Tensor]]] = None,
    ) -> None:
        super().__init__()
        if num_features <= 0:
            raise ValueError("num_features must be positive")
        self.num_features = int(num_features)
        self.eps = float(eps)
        self.momentum = momentum
        self.affine = bool(affine)
        self.track_running_stats = bool(track_running_stats)
        self.process_group = process_group if process_group is not None else group
        self.all_reduce = all_reduce
        self.world_size = world_size if world_size is not None else num_replicas
        self.rank = rank

        factory_kwargs = {"device": device, "dtype": dtype}
        if self.affine:
            self.weight = nn.Parameter(torch.ones(num_features, **factory_kwargs))
            self.bias = nn.Parameter(torch.zeros(num_features, **factory_kwargs))
        else:
            self.register_parameter("weight", None)
            self.register_parameter("bias", None)

        if self.track_running_stats:
            self.register_buffer(
                "running_mean", torch.zeros(num_features, **factory_kwargs)
            )
            self.register_buffer(
                "running_var", torch.ones(num_features, **factory_kwargs)
            )
            self.register_buffer(
                "num_batches_tracked",
                torch.tensor(0, dtype=torch.long, device=device),
            )
        else:
            self.register_buffer("running_mean", None)
            self.register_buffer("running_var", None)
            self.register_buffer("num_batches_tracked", None)

        self._accumulator = MaskedNormAccumulator(
            eps=self.eps,
            momentum=self.momentum,
            process_group=self.process_group,
            all_reduce=self.all_reduce,
            world_size=self.world_size,
            rank=self.rank,
        )
        self.last_stats = None

    def __len__(self) -> int:
        return len(self._accumulator)

    def add(self, input: Any, mask: Any = None):
        self._accumulator.add(input, mask)
        return self

    def add_step(self, inputs: Any, masks: Any = None):
        self._accumulator.add_step(inputs, masks)
        return self

    def add_microbatch(self, input: Any, mask: Any = None):
        self._accumulator.add_microbatch(input, mask)
        return self

    add_replica = add_microbatch
    accumulate = add_microbatch

    def add_replicas(self, inputs: Any, masks: Any = None):
        self._accumulator.add_replicas(inputs, masks)
        return self

    def reset(self) -> None:
        self._accumulator.reset()

    def reset_parameters(self) -> None:
        if self.affine:
            nn.init.ones_(self.weight)
            nn.init.zeros_(self.bias)
        if self.track_running_stats:
            with torch.no_grad():
                self.running_mean.zero_()
                self.running_var.fill_(1.0)
                self.num_batches_tracked.zero_()

    def finalize(
        self,
        *,
        return_stats: bool = False,
        return_running_stats: Optional[bool] = None,
        clear: bool = True,
    ) -> Any:
        result: MaskedBatchNormResult = self._accumulator.finalize(
            weight=self.weight if self.affine else None,
            bias=self.bias if self.affine else None,
            running_mean=self.running_mean if self.track_running_stats else None,
            running_var=self.running_var if self.track_running_stats else None,
            training=self.training,
            update_running_stats=self.track_running_stats,
            num_batches_tracked=self.num_batches_tracked,
            return_stats=True,
            clear=clear,
        )
        self.last_stats = result.stats
        if return_running_stats is not None:
            return_stats = bool(return_running_stats)
        return result if return_stats else result.output

    compute = finalize
    flush = finalize

    def extra_repr(self) -> str:
        return (
            f"{self.num_features}, eps={self.eps}, momentum={self.momentum}, "
            f"affine={self.affine}, track_running_stats={self.track_running_stats}"
        )


DistributedMaskedBatchNorm2d = MaskedBatchNorm2d
SyncMaskedBatchNorm2d = MaskedBatchNorm2d
MaskedNormalization2d = MaskedBatchNorm2d
MaskedBatchNorm = MaskedBatchNorm2d
DistributedMaskedBatchNorm = MaskedBatchNorm2d
SyncMaskedBatchNorm = MaskedBatchNorm2d
MaskedNorm2d = MaskedBatchNorm2d
MaskedSyncBatchNorm = MaskedBatchNorm2d
MaskedSyncBatchNorm2d = MaskedBatchNorm2d
MaskedBatchNormAccumulator = MaskedBatchNormAccumulator2d
DistributedMaskedBatchNorm2dAccumulator = MaskedBatchNormAccumulator2d
DistributedMaskedNormAccumulator2d = MaskedBatchNormAccumulator2d
MaskedBatchNorm2D = MaskedBatchNorm2d
DistributedMaskedBatchNorm2D = MaskedBatchNorm2d
SyncMaskedBatchNorm2D = MaskedBatchNorm2d
MaskedSyncBatchNorm2D = MaskedBatchNorm2d
MaskedBN2d = MaskedBatchNorm2d
DistributedMaskedBN2d = MaskedBatchNorm2d
SyncMaskedBN2d = MaskedBatchNorm2d


__all__ = [
    "DistributedMaskedBatchNorm",
    "DistributedMaskedBatchNorm2dAccumulator",
    "DistributedMaskedBatchNorm2d",
    "DistributedMaskedBatchNorm2D",
    "DistributedMaskedBN2d",
    "DistributedMaskedNormAccumulator2d",
    "MaskedBatchNorm",
    "MaskedBN2d",
    "MaskedBatchNorm2d",
    "MaskedBatchNorm2D",
    "MaskedBatchNormAccumulator",
    "MaskedBatchNormAccumulator2d",
    "MaskedNorm2d",
    "MaskedNormalization2d",
    "MaskedSyncBatchNorm",
    "MaskedSyncBatchNorm2d",
    "MaskedSyncBatchNorm2D",
    "SyncMaskedBatchNorm",
    "SyncMaskedBatchNorm2d",
    "SyncMaskedBatchNorm2D",
    "SyncMaskedBN2d",
]
