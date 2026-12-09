"""Threaded multi-replica driver used to exercise the assignment module.

Each replica only receives its own slice of the feature matrix and weights.
Prototype leaves are cloned per replica (as in DDP) and their gradients are
all-reduced after backward, reproducing the shared-prototype training
semantics without ever centralizing the features or similarity matrix.
"""

from __future__ import annotations

from dataclasses import dataclass

import torch
from threading import Thread

from .comm import VirtualComm
from .sinkhorn import (
    cross_replica_loss,
    local_similarity,
    online_proto_assignment,
)


@dataclass
class ReplicaOutput:
    rank: int
    assignment: torch.Tensor
    loss: torch.Tensor
    features: torch.Tensor
    prototypes: torch.Tensor


@dataclass
class DistributedRun:
    group: VirtualComm
    replicas: list[ReplicaOutput]
    feature_splits: list[torch.Tensor]

    @property
    def world_size(self) -> int:
        return self.group.world_size

    def global_assignment(self) -> torch.Tensor:
        return torch.cat([item.assignment for item in self.replicas], dim=0)

    def global_feature_grad(self) -> torch.Tensor:
        return torch.cat(
            [item.features.grad for item in self.replicas], dim=0
        )

    def prototype_grad(self) -> torch.Tensor:
        # Every replica's prototype gradient was all-reduced, so they agree.
        return self.replicas[0].prototypes.grad

    def loss_value(self) -> torch.Tensor:
        return self.replicas[0].loss.detach()


def make_splits(
    n_samples: int, world_size: int, generator: torch.Generator
) -> list[torch.Tensor]:
    """Random uneven split, explicitly including empty replicas."""
    if world_size < 1:
        raise ValueError("world_size must be positive")
    # Dirichlet widths give arbitrary non-uniform shard sizes; force at least
    # one empty replica for world_size >= 3 to cover the empty-rank path.
    widths = torch.distributions.Dirichlet(
        torch.full((world_size,), 0.5)
    ).sample(generator=generator)
    counts = torch.floor(widths * n_samples).to(torch.long)
    leftover = n_samples - int(counts.sum())
    for _ in range(leftover):
        counts[int(torch.randint(world_size, (1,), generator=generator))] += 1
    if world_size >= 3:
        donor = int(torch.argmax(counts))
        empty_rank = int(
            torch.randint(world_size, (1,), generator=generator)
        )
        if empty_rank != donor and counts[donor] > 0:
            counts[empty_rank], counts[donor] = 0, (
                counts[donor] + counts[empty_rank]
            )
    # When there are more replicas than samples, guarantee genuinely empty
    # ranks instead of relying on the random allocation.
    if n_samples < world_size:
        nonzero = (counts > 0).nonzero(as_tuple=False).flatten().tolist()
        needed = world_size - n_samples
        for rank in nonzero[:needed]:
            donor = int(torch.argmax(counts))
            if rank != donor:
                counts[donor] += counts[rank]
                counts[rank] = 0
    assert int(counts.sum()) == n_samples
    permutation = torch.randperm(n_samples, generator=generator)
    splits: list[torch.Tensor] = []
    start = 0
    for count in counts.tolist():
        end = start + count
        splits.append(permutation[start:end])
        start = end
    return splits


def run_distributed(
    features: torch.Tensor,
    prototypes: torch.Tensor,
    sample_weights: torch.Tensor,
    temperature: float,
    n_iters: int,
    group: VirtualComm,
    feature_splits: list[torch.Tensor],
) -> DistributedRun:
    """Execute forward/backward on ``world_size`` replica threads."""
    if len(feature_splits) != group.world_size:
        raise ValueError("feature_splits must contain one slice per replica")
    outputs: list[ReplicaOutput | None] = [None] * group.world_size

    def worker_body(rank: int) -> None:
        index = feature_splits[rank]
        local_features = (
            features[index]
            .detach()
            .clone()
            .requires_grad_(features.requires_grad)
        )
        local_prototypes = (
            prototypes.detach().clone().requires_grad_(prototypes.requires_grad)
        )
        local_weights = sample_weights[index].detach().clone()

        similarities = local_similarity(
            local_features, local_prototypes, temperature
        )
        assignment = online_proto_assignment(
            similarities, local_weights, group, n_iters=n_iters
        )
        loss = cross_replica_loss(
            similarities, assignment, local_weights, group
        )
        # Align ranks before backward so collective ordering matches forward.
        group.barrier()
        loss.backward()
        # DDP-style gradient synchronization for the shared prototype bank.
        group.mark_stage("grad_sync")
        synced_proto_grad = group.all_reduce_sum(
            local_prototypes.grad.detach().clone().reshape(-1)
        ).reshape(local_prototypes.shape)
        local_prototypes.grad = synced_proto_grad
        outputs[rank] = ReplicaOutput(
            rank=rank,
            assignment=assignment.detach(),
            loss=loss.detach(),
            features=local_features,
            prototypes=local_prototypes,
        )

    errors: list[BaseException] = []

    def worker(rank: int) -> None:
        try:
            worker_body(rank)
        except BaseException as exc:  # propagate to the joining thread
            errors.append(exc)

    threads = [
        Thread(target=worker, args=(rank,))
        for rank in range(group.world_size)
    ]
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join()
    if errors:
        raise errors[0]
    return DistributedRun(
        group=group,
        replicas=[item for item in outputs if item is not None],
        feature_splits=feature_splits,
    )
