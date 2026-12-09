"""Shard workers, an in-process all-reduce transport and the coordinator.

The machinery simulates data-parallel preference training inside one CPU
process so that forward/backward numerics can be checked directly:

* every :class:`ShardWorker` owns only its local slice of the preference
  batch and exchanges scalars (local valid pair count, local loss sum) or
  parameter-sized gradients through :class:`TensorTransport`;
* a vocabulary-wide tensor (``[*, vocab]`` or larger) is rejected by the
  transport, so no shard can ever aggregate the full global log-probability
  tensor;
* each local loss is divided by the **global** number of valid pairs before
  ``backward``.  After the gradients are summed across shards the result is
  algebraically identical to one unsharded mean reduction, including the
  order of the floating point additions, because every pair loss appears
  exactly once and micro-batches are concatenated in pair order;
* empty shards and fully-masked shards simply contribute zero.
"""

from __future__ import annotations

from dataclasses import dataclass, field

import torch
from torch import nn

from .data import PreferenceBatch
from .loss import (
    dpo_pair_loss,
    mean_over_global_pairs,
    response_logp_stats,
)
from .model import PolicyLM


class ForbiddenTensorError(RuntimeError):
    """Raised when a vocabulary-sized activation would cross a shard."""


class TensorTransport:
    """In-process stand-in for a ring/all-reduce communication layer."""

    def __init__(self, vocab_size: int):
        self.vocab_size = int(vocab_size)
        self._scalars: list[tuple[str, float]] = []
        self._gradients: list[dict[str, torch.Tensor]] = []

    def push_scalar(self, name: str, value: float) -> None:
        self._scalars.append((name, float(value)))

    def sum_scalar(self, name: str) -> float:
        return sum(value for key, value in self._scalars if key == name)

    def push_gradients(self, named_grads: dict[str, torch.Tensor]) -> None:
        for tensor in named_grads.values():
            self._guard_local_tensor(tensor)
        self._gradients.append({name: grad.detach().clone() for name, grad in named_grads.items()})

    def all_reduce_gradients(
        self, parameters: dict[str, nn.Parameter], num_contributors: int
    ) -> dict[str, torch.Tensor]:
        """Sum every contributor's gradients; absent shards contribute zero."""
        reduced: dict[str, torch.Tensor] = {}
        for name, parameter in parameters.items():
            acc = torch.zeros_like(parameter.data)
            for contribution in self._gradients:
                if name in contribution:
                    acc.add_(contribution[name])
            if num_contributors != len(self._gradients):
                # Empty shards push an explicit zero bucket, so lengths match;
                # anything else is a programming error, not a numerical case.
                raise RuntimeError(
                    f"expected {num_contributors} gradient buckets, got {len(self._gradients)}"
                )
            reduced[name] = acc
        return reduced

    def _guard_local_tensor(self, tensor: torch.Tensor) -> None:
        # Any tensor carrying the full vocabulary dimension is an activation
        # that must stay local; parameter gradients are parameter shaped and
        # never have an explicit time dimension, but a [K, vocab] activation
        # always has >= 2 dims with the last one equal to vocab_size.
        if tensor.dim() >= 2 and int(tensor.shape[-1]) == self.vocab_size:
            raise ForbiddenTensorError(
                "refusing to exchange a vocabulary-wide tensor across shards: "
                f"shape {tuple(tensor.shape)}"
            )


@dataclass
class ShardOutput:
    """Diagnostics retained from one shard/micro-batch forward-backward."""

    shard_id: int
    num_pairs: int
    num_valid_pairs: int
    num_valid_tokens: int
    local_loss_sum: float
    scaled_loss: float
    peak_logit_rows: int
    chosen_valid_embeds: torch.Tensor | None = None
    rejected_valid_embeds: torch.Tensor | None = None
    chosen_full_embeds: torch.Tensor | None = None
    rejected_full_embeds: torch.Tensor | None = None
    pair_loss: torch.Tensor | None = None
    margin: torch.Tensor | None = None


@dataclass
class ShardWorker:
    """One data-parallel worker: a local batch slice on a shared CPU model."""

    shard_id: int
    policy: PolicyLM
    reference: PolicyLM
    transport: TensorTransport
    beta: float = 0.1
    length_normalized: bool = False
    history: list[ShardOutput] = field(default_factory=list)
    _gradient_buffer: dict[str, torch.Tensor] = field(default_factory=dict, repr=False)

    def zero_grad(self) -> None:
        self.policy.zero_grad(set_to_none=True)
        self._gradient_buffer = {
            name: torch.zeros_like(param.data) for name, param in self.policy.named_parameters()
        }

    def run_microbatch(
        self, microbatch: PreferenceBatch, num_global_valid_pairs: int
    ) -> ShardOutput:
        """Forward + backward on one micro-batch; loss scaled for the mean."""
        valid_tokens = microbatch.num_valid_tokens()
        if microbatch.size == 0 or microbatch.num_valid_pairs() == 0:
            # Empty / fully-masked shard: no graph, no communication of
            # activations, and an explicit zero gradient bucket later.
            result = ShardOutput(
                shard_id=self.shard_id,
                num_pairs=microbatch.size,
                num_valid_pairs=0,
                num_valid_tokens=valid_tokens,
                local_loss_sum=0.0,
                scaled_loss=0.0,
                peak_logit_rows=0,
            )
            self.history.append(result)
            return result

        chosen = response_logp_stats(
            self.policy, self.reference, microbatch.chosen_ids, microbatch.chosen_mask
        )
        rejected = response_logp_stats(
            self.policy, self.reference, microbatch.rejected_ids, microbatch.rejected_mask
        )
        pair_loss, margin = dpo_pair_loss(
            chosen,
            rejected,
            beta=self.beta,
            length_normalized=self.length_normalized,
        )
        local_loss_sum = pair_loss.sum()
        scaled_loss = mean_over_global_pairs(local_loss_sum, num_global_valid_pairs)
        scaled_loss.backward()
        self._accumulate_local_gradients()

        result = ShardOutput(
            shard_id=self.shard_id,
            num_pairs=microbatch.size,
            num_valid_pairs=microbatch.num_valid_pairs(),
            num_valid_tokens=valid_tokens,
            local_loss_sum=float(local_loss_sum.detach()),
            scaled_loss=float(scaled_loss.detach()),
            peak_logit_rows=int(chosen.logits.shape[0] + rejected.logits.shape[0]),
            chosen_valid_embeds=chosen.valid_embeds.detach(),
            rejected_valid_embeds=rejected.valid_embeds.detach(),
            chosen_full_embeds=chosen.full_embeds,
            rejected_full_embeds=rejected.full_embeds,
            pair_loss=pair_loss.detach(),
            margin=margin.detach(),
        )
        self.history.append(result)
        return result

    def push_local_reductions(self, outputs: list[ShardOutput]) -> None:
        valid_pairs = sum(item.num_valid_pairs for item in outputs)
        loss_sum = sum(item.local_loss_sum for item in outputs)
        self.transport.push_scalar("num_valid_pairs", valid_pairs)
        self.transport.push_scalar("loss_sum", loss_sum)

    def push_gradients(self) -> None:
        # The buffer is the worker-local accumulation across micro-batches.
        # It always contains every parameter, so empty/fully-masked shards
        # participate with an explicit zero bucket.
        self.transport.push_gradients(self._gradient_buffer)
        self.zero_grad()

    def _accumulate_local_gradients(self) -> None:
        for name, param in self.policy.named_parameters():
            if param.grad is not None:
                self._gradient_buffer[name].add_(param.grad.detach())
        self.policy.zero_grad(set_to_none=True)


@dataclass
class CoordinatorResult:
    loss: float
    gradients: dict[str, torch.Tensor]
    worker_outputs: list[list[ShardOutput]]


def align_hidden_gradients(
    pieces: list[tuple[torch.Tensor, torch.Tensor]],
) -> tuple[torch.Tensor, torch.Tensor]:
    """Reassemble shard-local input-hidden gradients in global position order.

    Args:
        pieces: list of ``(valid_keys, hidden_grad)`` tensors gathered from
            arbitrary shards.  ``valid_keys`` are the flattened
            ``row * time + column`` positions returned by the masked forward.

    Returns:
        Sorted ``(keys, gradients)`` so the result is directly comparable to
        the unsharded reference regardless of shard topology or permutation.
    """
    if not pieces:
        raise ValueError("at least one hidden-gradient piece is required")
    keys = torch.cat([piece[0] for piece in pieces])
    grads = torch.cat([piece[1] for piece in pieces], dim=0)
    order = torch.argsort(keys)
    return keys.index_select(0, order), grads.index_select(0, order)


class Coordinator:
    """Drives shard/micro-batch execution and the global reductions."""

    def __init__(
        self,
        policy: PolicyLM,
        reference: PolicyLM,
        *,
        beta: float = 0.1,
        length_normalized: bool = False,
    ):
        self.policy = policy
        self.reference = reference
        self.beta = beta
        self.length_normalized = length_normalized

    def run(
        self,
        shards: list[PreferenceBatch],
        *,
        microbatch_sizes: list[int] | None = None,
    ) -> CoordinatorResult:
        """Execute every shard, splitting each into micro-batches if requested.

        Args:
            shards: local preference slices, empty shards allowed.
            microbatch_sizes: optional per-shard maximum micro-batch sizes
                (in pairs).  Gradient accumulation keeps the result identical
                to a single forward over the shard.
        """
        if not shards:
            raise ValueError("at least one shard is required")

        num_global_valid_pairs = sum(shard.num_valid_pairs() for shard in shards)
        if num_global_valid_pairs == 0:
            raise ValueError("the global batch contains no valid preference pair")

        transport = TensorTransport(vocab_size=self.policy.vocab_size)
        workers = [
            ShardWorker(
                shard_id=idx,
                policy=self.policy,
                reference=self.reference,
                transport=transport,
                beta=self.beta,
                length_normalized=self.length_normalized,
            )
            for idx in range(len(shards))
        ]

        all_outputs: list[list[ShardOutput]] = []
        for worker, shard in zip(workers, shards):
            worker.zero_grad()
            outputs = []
            for microbatch in self._split_microbatches(shard, microbatch_sizes, worker.shard_id):
                outputs.append(worker.run_microbatch(microbatch, num_global_valid_pairs))
            worker.push_local_reductions(outputs)
            worker.push_gradients()
            all_outputs.append(outputs)

        parameters = dict(self.policy.named_parameters())
        gradients = transport.all_reduce_gradients(parameters, num_contributors=len(shards))
        global_loss = transport.sum_scalar("loss_sum") / float(
            transport.sum_scalar("num_valid_pairs")
        )
        return CoordinatorResult(
            loss=float(global_loss),
            gradients=gradients,
            worker_outputs=all_outputs,
        )

    @staticmethod
    def _split_microbatches(
        shard: PreferenceBatch, microbatch_sizes: list[int] | None, shard_id: int
    ) -> list[PreferenceBatch]:
        if microbatch_sizes is None:
            return [shard]
        chunk = int(microbatch_sizes[shard_id])
        if chunk < 1:
            raise ValueError("micro-batch sizes must be >= 1")
        if shard.size == 0:
            return [shard]
        return [shard.take(torch.arange(start, min(start + chunk, shard.size)))
                for start in range(0, shard.size, chunk)]
