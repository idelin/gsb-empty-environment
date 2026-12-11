"""High-level MoCo wrapper with a distributed momentum queue."""

from __future__ import annotations

import copy
from typing import Any, Optional, Sequence

import torch
from torch import nn

from ._distributed import distributed_ready, process_group_info
from .ema import update_momentum_encoder
from .loss import distributed_info_nce_loss
from .queue import MomentumQueue


def _infer_feature_dim(module: nn.Module) -> Optional[int]:
    for child in reversed(list(module.modules())):
        if isinstance(child, nn.Linear):
            return int(child.out_features)
        if isinstance(child, (nn.Conv1d, nn.Conv2d, nn.Conv3d)):
            return int(child.out_channels)
        if isinstance(child, (nn.BatchNorm1d, nn.BatchNorm2d, nn.BatchNorm3d)):
            return int(child.num_features)
        if isinstance(child, (nn.LayerNorm, nn.GroupNorm)):
            return int(child.normalized_shape[0])
    return None


class DistributedMoCo(nn.Module):
    """Online/momentum encoders plus a synchronized fixed-size negative queue.

    ``forward(x_q, x_k)`` computes the distributed contrastive loss.
    ``train_step`` performs backward, optional gradient reduction, optimizer
    step, one global EMA update, and one global queue enqueue.

    With an initialized process group the current key batch is gathered
    automatically.  For same-interpreter replicas, ``train_step`` uses a
    two-phase staging path that builds the rank-ordered global key batch when
    the last replica arrives.  Direct calls to ``forward``/``contrastive_loss``
    should pass ``all_rank_keys`` because a synchronous collective cannot block
    one Python call while another rank is called sequentially in the same
    thread.
    """

    def __init__(
        self,
        online_encoder: nn.Module,
        momentum_encoder: Optional[nn.Module] = None,
        *,
        capacity: Optional[int] = None,
        queue_size: Optional[int] = None,
        K: Optional[int] = None,
        feature_dim: Optional[int] = None,
        feat_dim: Optional[int] = None,
        dim: Optional[int] = None,
        momentum: Optional[float] = None,
        m: Optional[float] = None,
        temperature: Optional[float] = None,
        T: Optional[float] = None,
        world_size: Optional[int] = None,
        rank: Optional[int] = None,
        num_replicas: Optional[int] = None,
        replica_id: Optional[int] = None,
        process_group: Any = None,
        replica_group: Any = None,
        auto_group: bool = True,
        auto_group_key: Any = None,
        dtype: Any = torch.float32,
        device: Any = "cpu",
        loss_reduction: str = "mean",
        ema_buffers: bool = False,
    ):
        super().__init__()
        self.online_encoder = online_encoder
        if momentum_encoder is None:
            momentum_encoder = copy.deepcopy(online_encoder)
        self.momentum_encoder = momentum_encoder
        for parameter in self.momentum_encoder.parameters():
            parameter.requires_grad_(False)

        pg_rank, pg_world_size = process_group_info(process_group)
        self.process_group = process_group
        replica_counts = [
            value for value in (world_size, num_replicas) if value is not None
        ]
        if len(set(int(value) for value in replica_counts)) > 1:
            raise ValueError("world_size/num_replicas aliases disagree")
        if replica_counts:
            world_size = replica_counts[0]
        replica_ids = [value for value in (rank, replica_id) if value is not None]
        if len(set(int(value) for value in replica_ids)) > 1:
            raise ValueError("rank/replica_id aliases disagree")
        if replica_ids:
            rank = replica_ids[0]
        rank_auto = rank is None and not distributed_ready(process_group)
        if replica_group is not None:
            if world_size is None:
                world_size = replica_group.world_size
        self.world_size = int(pg_world_size if world_size is None else world_size)
        self.rank = int(pg_rank if rank is None else rank)
        self._rank_auto = bool(rank_auto)
        if self.world_size < 1:
            raise ValueError("world_size must be positive")
        if not 0 <= self.rank < self.world_size:
            raise ValueError("rank outside world_size")
        if distributed_ready(process_group) and self.world_size != pg_world_size:
            raise ValueError("world_size does not match the process group")
        if distributed_ready(process_group) and self.rank != pg_rank:
            raise ValueError("rank does not match the process group")

        capacities = [
            value for value in (capacity, queue_size, K) if value is not None
        ]
        if not capacities:
            resolved_capacity = 65536
        else:
            if len(set(int(value) for value in capacities)) != 1:
                raise ValueError("capacity/queue_size/K aliases disagree")
            resolved_capacity = int(capacities[0])
        if resolved_capacity <= 0:
            raise ValueError("capacity must be positive")

        dims = [value for value in (feature_dim, feat_dim, dim) if value is not None]
        if len(set(int(value) for value in dims)) > 1:
            raise ValueError("feature_dim/feat_dim/dim aliases disagree")
        resolved_dim = int(dims[0]) if dims else None
        if resolved_dim is None:
            resolved_dim = _infer_feature_dim(online_encoder)
        self.capacity = resolved_capacity
        self.feature_dim = None if resolved_dim is None else int(resolved_dim)
        momenta = [value for value in (momentum, m) if value is not None]
        if not momenta:
            resolved_momentum = 0.999
        else:
            if len(set(float(value) for value in momenta)) != 1:
                raise ValueError("momentum/m aliases disagree")
            resolved_momentum = float(momenta[0])
        if not 0.0 <= resolved_momentum <= 1.0:
            raise ValueError("momentum must lie in [0, 1]")
        temperatures = [value for value in (temperature, T) if value is not None]
        if not temperatures:
            resolved_temperature = 0.07
        else:
            if len(set(float(value) for value in temperatures)) != 1:
                raise ValueError("temperature/T aliases disagree")
            resolved_temperature = float(temperatures[0])
        if resolved_temperature <= 0:
            raise ValueError("temperature must be positive")
        self.momentum = resolved_momentum
        self.temperature = resolved_temperature
        self.loss_reduction = str(loss_reduction)
        self.ema_buffers = bool(ema_buffers)
        self.dtype = dtype
        self.device = device
        self.replica_group = replica_group
        self.auto_group = bool(auto_group)
        self.auto_group_key = auto_group_key

        if self.feature_dim is None:
            self.queue = None
        else:
            self.queue = MomentumQueue(
                capacity=self.capacity,
                dim=self.feature_dim,
                world_size=self.world_size,
                rank=None if self._rank_auto else self.rank,
                process_group=process_group,
                replica_group=replica_group,
                auto_group=auto_group,
                auto_group_key=auto_group_key,
                dtype=dtype,
                device=device,
            )
            if self._rank_auto:
                self.rank = self.queue.rank
                self._rank_auto = False

    def _ensure_queue(self, feature_dim: int) -> MomentumQueue:
        if self.queue is None:
            self.feature_dim = int(feature_dim)
            self.queue = MomentumQueue(
                capacity=self.capacity,
                dim=self.feature_dim,
                world_size=self.world_size,
                rank=None if self._rank_auto else self.rank,
                process_group=self.process_group,
                replica_group=self.replica_group,
                auto_group=self.auto_group,
                auto_group_key=self.auto_group_key,
                dtype=self.dtype,
                device=self.device,
            )
            if self._rank_auto:
                self.rank = self.queue.rank
                self._rank_auto = False
        if int(self.queue.dim) != int(feature_dim):
            raise ValueError(
                f"feature dimension mismatch: queue has {self.queue.dim}, got {feature_dim}"
            )
        return self.queue

    @property
    def K(self) -> int:
        return self.capacity

    @property
    def queue_size(self) -> int:
        return self.capacity

    @property
    def m(self) -> float:
        return self.momentum

    @property
    def T(self) -> float:
        return self.temperature

    @property
    def encoder_q(self) -> nn.Module:
        return self.online_encoder

    @property
    def encoder_k(self) -> nn.Module:
        return self.momentum_encoder

    @property
    def queue_ptr(self) -> torch.Tensor:
        if self.queue is None:
            raise RuntimeError("queue has not been initialized")
        return self.queue.queue_ptr

    def encode_online(self, inputs: torch.Tensor) -> torch.Tensor:
        return self.online_encoder(inputs)

    def encode_momentum(self, inputs: torch.Tensor) -> torch.Tensor:
        with torch.no_grad():
            return self.momentum_encoder(inputs)

    def contrastive_loss(
        self,
        queries: torch.Tensor,
        keys: torch.Tensor,
        *,
        all_rank_keys: Optional[Sequence[torch.Tensor]] = None,
        keys_global: Optional[torch.Tensor] = None,
        global_sizes: Optional[Sequence[int]] = None,
        local_offset: Optional[int] = None,
        queue: Any = None,
    ) -> torch.Tensor:
        if queries.shape[1] != keys.shape[1]:
            raise ValueError("online and momentum feature dimensions differ")
        queue = self._ensure_queue(int(queries.shape[1])) if queue is None else queue

        if (
            local_offset is None
            and all_rank_keys is not None
            and 0 <= self.rank <= len(all_rank_keys)
        ):
            local_offset = int(sum(int(item.shape[0]) for item in all_rank_keys[: self.rank]))
        elif (
            local_offset is None
            and keys_global is not None
            and self.world_size > 1
            and global_sizes is None
        ):
            local_offset = int(self.rank * queries.shape[0])

        return distributed_info_nce_loss(
            queries,
            keys,
            queue=queue,
            temperature=self.temperature,
            world_size=self.world_size,
            rank=self.rank,
            process_group=self.process_group,
            reduction=self.loss_reduction,
            keys_global=keys_global,
            all_rank_keys=all_rank_keys,
            global_sizes=global_sizes,
            local_offset=local_offset,
        )

    def forward(
        self,
        inputs_q: torch.Tensor,
        inputs_k: Optional[torch.Tensor] = None,
        *,
        all_rank_keys: Optional[Sequence[torch.Tensor]] = None,
        keys_global: Optional[torch.Tensor] = None,
        global_sizes: Optional[Sequence[int]] = None,
        local_offset: Optional[int] = None,
        return_embeddings: bool = False,
    ):
        if inputs_k is None:
            if inputs_q.shape[0] == 0 and self.feature_dim is not None:
                embeddings = inputs_q.new_zeros((0, self.feature_dim))
            else:
                embeddings = self.encode_online(inputs_q)
            return (embeddings, None) if return_embeddings else embeddings
        if inputs_q.shape[0] == 0:
            feature_dim = self.feature_dim
            if feature_dim is None and inputs_q.ndim > 1:
                feature_dim = int(inputs_q.shape[-1])
            if feature_dim is None and inputs_k.ndim > 1:
                feature_dim = int(inputs_k.shape[-1])
            if feature_dim is None:
                raise ValueError("feature_dim is required for an empty local micro-batch")
            queries = inputs_q.new_zeros((0, feature_dim))
            keys = inputs_k.new_zeros((0, feature_dim))
        else:
            queries = self.encode_online(inputs_q)
            keys = self.encode_momentum(inputs_k)
        loss = self.contrastive_loss(
            queries,
            keys,
            all_rank_keys=all_rank_keys,
            keys_global=keys_global,
            global_sizes=global_sizes,
            local_offset=local_offset,
        )
        if inputs_q.shape[0] == 0:
            loss = loss + self._empty_loss()
        if return_embeddings:
            return loss, queries, keys
        return loss

    def _empty_loss(self) -> torch.Tensor:
        parameters = [p for p in self.online_encoder.parameters() if p.requires_grad]
        if not parameters:
            return torch.zeros((), dtype=torch.float32)
        return sum(parameter.sum() for parameter in parameters) * 0.0

    def sync_gradients(self, *, average: bool = True) -> None:
        ddp_type = getattr(torch.nn.parallel, "DistributedDataParallel", ())
        if ddp_type and isinstance(self.online_encoder, ddp_type):
            return
        if self.queue is not None and self.queue.replica_group is not None:
            self.queue.replica_group.submit_gradients(
                self.online_encoder,
                self.rank,
                average=average,
            )
            return
        from ._distributed import all_reduce_gradients, distributed_ready

        if distributed_ready(self.process_group):
            all_reduce_gradients(
                self.online_encoder,
                process_group=self.process_group,
                average=average,
            )

    def update_queue(self, keys: torch.Tensor) -> None:
        self._ensure_queue(int(keys.shape[-1])).enqueue(keys)

    def update_momentum(self) -> None:
        update_momentum_encoder(
            self.momentum_encoder,
            self.online_encoder,
            momentum=self.momentum,
            ema_buffers=self.ema_buffers,
        )

    def update_momentum_encoder(self) -> None:
        self.update_momentum()

    def _momentum_update_key_encoder(self) -> None:
        self.update_momentum()

    def enqueue(self, keys: torch.Tensor) -> None:
        self.update_queue(keys)

    def dequeue_and_enqueue(self, keys: torch.Tensor) -> None:
        self.update_queue(keys)

    def _dequeue_and_enqueue(self, keys: torch.Tensor) -> None:
        self.update_queue(keys)

    def after_optimizer_step(self, keys: torch.Tensor) -> None:
        """One global EMA update followed by one global queue update."""

        self.update_momentum()
        self.update_queue(keys)

    def train_step(
        self,
        inputs_q: torch.Tensor,
        inputs_k: Optional[torch.Tensor] = None,
        optimizer: Optional[torch.optim.Optimizer] = None,
        *,
        all_rank_keys: Optional[Sequence[torch.Tensor]] = None,
        keys_global: Optional[torch.Tensor] = None,
        global_sizes: Optional[Sequence[int]] = None,
        local_offset: Optional[int] = None,
        sync: bool = True,
        average_gradients: bool = True,
        update_momentum: bool = True,
        enqueue: bool = True,
    ) -> torch.Tensor:
        if inputs_k is None:
            inputs_k = inputs_q
        if optimizer is not None:
            optimizer.zero_grad(set_to_none=True)

        if inputs_q.shape[0] == 0:
            feature_dim = self.feature_dim
            if feature_dim is None and inputs_q.ndim > 1:
                feature_dim = int(inputs_q.shape[-1])
            if feature_dim is None and inputs_k.ndim > 1:
                feature_dim = int(inputs_k.shape[-1])
            if feature_dim is None:
                raise ValueError("feature_dim is required for an empty local micro-batch")
            queries = inputs_q.new_zeros((0, feature_dim))
            keys = inputs_k.new_zeros((0, feature_dim))
        else:
            queries = self.encode_online(inputs_q)
            keys = self.encode_momentum(inputs_k)

        if self.queue is None:
            feature_dim = int(queries.shape[1]) if queries.ndim > 1 else self.feature_dim
            if feature_dim is None:
                raise ValueError("feature_dim could not be inferred from encoder outputs")
            self._ensure_queue(feature_dim)

        in_process_group = (
            self.queue.replica_group
            if self.queue is not None and self.queue.replica_group is not None
            else None
        )
        if (
            sync
            and in_process_group is not None
            and in_process_group.world_size > 1
            and keys_global is None
            and all_rank_keys is None
        ):
            completed = in_process_group.submit_auto_training_step(
                self,
                optimizer,
                self.rank,
                queries,
                keys,
                average=average_gradients,
                update_momentum=update_momentum,
                enqueue=enqueue,
            )
            if not completed:
                return (queries.sum() * 0.0).detach()
            return in_process_group.last_training_losses[self.rank]

        loss = self.contrastive_loss(
            queries,
            keys,
            all_rank_keys=all_rank_keys,
            keys_global=keys_global,
            global_sizes=global_sizes,
            local_offset=local_offset,
        )
        if inputs_q.shape[0] == 0:
            loss = loss + self._empty_loss()

        loss.backward()
        if (
            sync
            and self.queue is not None
            and self.queue.replica_group is not None
            and self.queue.replica_group.world_size > 1
        ):
            self.queue.replica_group.submit_training_step(
                self,
                optimizer,
                self.rank,
                keys,
                average=average_gradients,
                update_momentum=update_momentum,
                enqueue=enqueue,
            )
            return loss.detach()
        if sync:
            self.sync_gradients(average=average_gradients)
        if optimizer is not None:
            optimizer.step()
        if update_momentum:
            self.update_momentum()
        if enqueue:
            self.update_queue(keys)
        return loss.detach()

    def extra_repr(self) -> str:
        return (
            f"capacity={self.capacity}, feature_dim={self.feature_dim}, "
            f"momentum={self.momentum}, temperature={self.temperature}, "
            f"world_size={self.world_size}, rank={self.rank}, "
            f"loss_reduction={self.loss_reduction!r}"
        )


MoCo = DistributedMoCo


__all__ = ["DistributedMoCo", "MoCo"]
