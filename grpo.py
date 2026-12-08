"""Cross-replica GRPO loss and gradient alignment for CPU PyTorch.

The module is intentionally framework-agnostic at the tensor boundary.  The
high-level :func:`cross_replica_grpo_loss` accepts one shard per replica or
micro-batch, merges PromptGroupID statistics before computing advantages, and
normalizes all summed token objectives by one global denominator.

Vocabulary log-likelihoods are computed through :class:`VocabChunk` windows.
The default chunked implementation never builds a full ``[B, T, V]`` logits,
probability, or gradient tensor: forward work keeps only chunk logits and
per-position log-sum-exp statistics; backward recomputes one vocabulary chunk
at a time.
"""

from __future__ import annotations

from dataclasses import dataclass, field, fields
from typing import Any, Callable, Mapping, Sequence

import torch
import torch.nn as nn
import torch.nn.functional as F


__all__ = [
    "GRPOConfig",
    "VocabChunk",
    "GroupRewardStats",
    "GroupAdvantage",
    "GRPOShard",
    "ReplicaShard",
    "GRPOTerms",
    "ShardGRPOResult",
    "GRPOResult",
    "TokenLossResult",
    "TokenLoss",
    "PromptGroupID",
    "ResponseMask",
    "ChunkedGRPOPolicy",
    "PolicyRatio",
    "RefPolicyKL",
    "GroupAdvantageAggregator",
    "CrossReplicaGRPO",
    "CrossReplicaGRPOLoss",
    "DistributedGRPOLoss",
    "cross_replica_grpo_loss",
    "grpo_loss",
    "compute_group_advantages",
    "merge_cross_replica_advantages",
    "compute_policy_ratio",
    "compute_ref_policy_kl",
    "compute_grpo_terms",
    "align_response_mask",
    "iter_vocab_chunks",
    "chunked_token_log_probs",
    "chunked_token_log_probs_value",
    "chunked_sequence_log_probs",
    "chunked_vocab_log_probs",
    "chunked_vocab_log_likelihood",
    "cross_replica_grpo",
    "clone_module_gradients",
    "aggregate_replica_gradients",
]

GroupID = Any
ChunkLogitsFn = Callable[[int, int], torch.Tensor]
PromptGroupID = GroupID
ResponseMask = torch.Tensor


@dataclass(frozen=True)
class GRPOConfig:
    """Numerical and memory configuration for cross-replica GRPO."""

    clip_epsilon: float = 0.2
    kl_coef: float = 0.04
    advantage_epsilon: float = 1e-8
    vocab_size: int | None = None
    vocab_chunk_size: int = 256
    mask_shift: int = 1
    normalization: str = "valid_tokens"
    kl_estimator: str = "k3_unbiased"

    def __post_init__(self) -> None:
        if not 0.0 <= float(self.clip_epsilon) < 1.0:
            raise ValueError("clip_epsilon must be in [0, 1)")
        if float(self.kl_coef) < 0.0:
            raise ValueError("kl_coef must be non-negative")
        if float(self.advantage_epsilon) < 0.0:
            raise ValueError("advantage_epsilon must be non-negative")
        if int(self.vocab_chunk_size) < 1:
            raise ValueError("vocab_chunk_size must be positive")
        if self.normalization not in ("valid_tokens", "trajectory_mean"):
            raise ValueError("normalization must be 'valid_tokens' or 'trajectory_mean'")
        if self.kl_estimator not in ("k3_unbiased", "k3_new_ref", "token_forward_kl", "none"):
            raise ValueError(f"unsupported KL estimator: {self.kl_estimator}")


@dataclass(frozen=True)
class VocabChunk:
    """A half-open vocabulary interval ``[start, end)``."""

    index: int
    start: int
    end: int

    @property
    def width(self) -> int:
        return self.end - self.start

    def as_slice(self) -> slice:
        return slice(self.start, self.end)


def iter_vocab_chunks(vocab_size: int, chunk_size: int) -> list[VocabChunk]:
    """Return deterministic vocabulary chunks covering ``range(vocab_size)``."""

    vocab_size = int(vocab_size)
    chunk_size = max(1, int(chunk_size))
    if vocab_size <= 0:
        raise ValueError("vocab_size must be positive")
    return [
        VocabChunk(index=index, start=start, end=min(start + chunk_size, vocab_size))
        for index, start in enumerate(range(0, vocab_size, chunk_size))
    ]


def _merge_chunk_logsumexp(
    running_logsumexp: torch.Tensor | None, chunk_logsumexp: torch.Tensor
) -> torch.Tensor:
    """Stably merge two per-position log-sum-exp scalars."""

    if running_logsumexp is None:
        return chunk_logsumexp
    maximum = torch.maximum(running_logsumexp, chunk_logsumexp)
    return maximum + torch.log(
        torch.exp(running_logsumexp - maximum)
        + torch.exp(chunk_logsumexp - maximum)
    )


@dataclass(frozen=True)
class GroupRewardStats:
    """Global reward statistics for one PromptGroupID."""

    group_id: GroupID
    count: int
    mean: float
    population_std: float
    zero_variance: bool


@dataclass
class GroupAdvantage:
    """Advantages in concatenated shard order and their global group stats."""

    values: torch.Tensor
    statistics: dict[GroupID, GroupRewardStats]
    per_shard: list[torch.Tensor] = field(default_factory=list)

    def __iter__(self):
        yield self.values
        yield self.statistics


@dataclass
class GRPOShard:
    """One replica or one gradient-accumulation micro-batch.

    ``group_ids`` and ``rewards`` are row-aligned.  ``response_mask`` is usually
    aligned to the supervised log-probability positions.  A full sequence mask
    with one extra position is accepted and shifted by one automatically.
    """

    group_ids: Any
    rewards: Any
    response_mask: Any
    input_ids: Any = None
    target_ids: Any = None
    new_log_probs: Any = None
    old_log_probs: Any = None
    ref_log_probs: Any = None
    policy: Any = None
    ref_policy: Any = None
    vocab_size: int | None = None
    chunk_size: int | None = None
    mask_shift: int | None = None
    pad_token_id: int | None = None


ReplicaShard = GRPOShard


@dataclass
class GRPOTerms:
    """Masked per-token terms and their unnormalized global-shard sums."""

    policy_token: torch.Tensor
    kl_token: torch.Tensor
    ratio: torch.Tensor
    clipped_ratio: torch.Tensor
    policy_sum: torch.Tensor
    kl_sum: torch.Tensor
    denominator: int


@dataclass
class ShardGRPOResult:
    index: int
    group_ids: list[GroupID]
    advantages: torch.Tensor
    mask: torch.Tensor
    new_log_probs: torch.Tensor
    old_log_probs: torch.Tensor
    ref_log_probs: torch.Tensor | None
    terms: GRPOTerms


@dataclass
class GRPOResult:
    """Global scalar objective and all aligned intermediate diagnostics."""

    loss: torch.Tensor
    token_loss: torch.Tensor
    ref_policy_kl: torch.Tensor
    advantages: torch.Tensor
    group_ids: list[GroupID]
    group_statistics: dict[GroupID, GroupRewardStats]
    valid_tokens: int
    policy_sum: torch.Tensor
    kl_sum: torch.Tensor
    shards: list[ShardGRPOResult]
    config: GRPOConfig

    def backward(self, *args: Any, **kwargs: Any) -> None:
        self.loss.backward(*args, **kwargs)


TokenLossResult = GRPOResult
TokenLoss = GRPOResult


def normalize_group_ids(group_ids: Any) -> list[GroupID]:
    """Normalize tensor, NumPy-like, or Python group identifiers."""

    if isinstance(group_ids, torch.Tensor):
        values = group_ids.detach().cpu().tolist()
    elif isinstance(group_ids, Mapping):
        raise TypeError("group_ids must be a sequence, not a mapping")
    else:
        values = list(group_ids)

    normalized: list[GroupID] = []
    for value in values:
        if isinstance(value, torch.Tensor):
            value = value.detach().cpu().item()
        if isinstance(value, (list, tuple)):
            value = tuple(value)
        normalized.append(value)
    return normalized


def align_response_mask(
    response_mask: Any,
    target_shape: Sequence[int],
    *,
    shift: int = 1,
    pad_token_id: int | None = None,
    target_ids: torch.Tensor | None = None,
) -> torch.Tensor:
    """Return a boolean mask exactly aligned with token log-probabilities.

    The mask is authoritative for loss normalization.  Padding is isolated by
    the mask itself; an optional ``pad_token_id`` additionally removes padded
    target positions.
    """

    mask = torch.as_tensor(response_mask)
    target_shape = tuple(int(dim) for dim in target_shape)
    if mask.ndim != 2:
        raise ValueError(f"response_mask must be 2D [B, L], got shape {tuple(mask.shape)}")

    if tuple(mask.shape) != target_shape:
        target_length = target_shape[-1] if target_shape else int(mask.shape[-1])
        if int(mask.shape[-1]) == target_length + 1:
            mask = mask[..., 1:]
        elif int(shift) > 0 and int(mask.shape[-1]) == target_length + int(shift):
            mask = mask[..., int(shift):]
        elif int(mask.shape[-1]) == target_length:
            pass
        else:
            raise ValueError(
                "response_mask shape "
                f"{tuple(mask.shape)} cannot align with log-prob shape {target_shape}; "
                "pass a target-aligned mask or the matching full-sequence mask"
            )

    if tuple(mask.shape) != target_shape:
        raise ValueError(
            f"aligned response_mask shape {tuple(mask.shape)} != target shape {target_shape}"
        )

    mask = mask.to(dtype=torch.bool)
    if pad_token_id is not None and target_ids is not None:
        pad_id = torch.as_tensor(int(pad_token_id), dtype=target_ids.dtype, device=target_ids.device)
        mask = mask & (target_ids != pad_id)
    return mask


def _broadcast_advantages(
    advantages: Any,
    batch_size: int,
    length: int,
    dtype: torch.dtype,
    device: torch.device,
) -> torch.Tensor:
    advantage = torch.as_tensor(advantages).detach().to(device=device, dtype=dtype)
    if advantage.ndim == 1:
        if int(advantage.shape[0]) != batch_size:
            raise ValueError(f"advantages length {advantage.shape[0]} != batch size {batch_size}")
        return advantage[:, None].expand(batch_size, length)
    if advantage.ndim == 2 and tuple(advantage.shape) == (batch_size, length):
        return advantage
    raise ValueError(
        f"advantages must have shape [{batch_size}] or [{batch_size}, {length}], "
        f"got {tuple(advantage.shape)}"
    )


def compute_group_advantages(
    group_ids: Any,
    rewards: Any,
    advantage_epsilon: float = 1e-8,
) -> GroupAdvantage:
    """Compute population-standardized GRPO advantages from global rewards.

    All rows sharing a ``PromptGroupID`` are pooled before mean/variance.  A
    zero-variance group receives exactly zero advantages instead of dividing by
    zero.  Statistics are accumulated in float64 when rewards are floating
    point to reduce order sensitivity in high-precision comparisons.
    """

    ids = normalize_group_ids(group_ids)
    reward_tensor = torch.as_tensor(rewards).detach().reshape(-1)
    if len(ids) != int(reward_tensor.numel()):
        raise ValueError(
            f"group_ids count {len(ids)} does not match rewards count {reward_tensor.numel()}"
        )

    stats_dtype = torch.float64 if reward_tensor.is_floating_point() else torch.float32
    pooled_rewards = reward_tensor.to(stats_dtype)
    advantages = torch.zeros_like(pooled_rewards)
    statistics: dict[GroupID, GroupRewardStats] = {}

    indices_by_group: dict[GroupID, list[int]] = {}
    for row_index, group_id in enumerate(ids):
        indices_by_group.setdefault(group_id, []).append(row_index)

    for group_id, row_indices in indices_by_group.items():
        index_tensor = torch.tensor(row_indices, dtype=torch.long)
        group_rewards = pooled_rewards[index_tensor]
        count = int(group_rewards.numel())
        mean = group_rewards.mean()
        if count > 1:
            variance = group_rewards.var(unbiased=False)
            variance = torch.clamp(variance, min=0.0)
            std = torch.sqrt(variance)
        else:
            std = torch.zeros((), dtype=stats_dtype)

        zero_variance = float(std.detach().cpu()) == 0.0
        if zero_variance:
            group_advantages = torch.zeros_like(group_rewards)
        else:
            denominator = std + float(advantage_epsilon)
            group_advantages = (group_rewards - mean) / denominator

        advantages[index_tensor] = group_advantages
        statistics[group_id] = GroupRewardStats(
            group_id=group_id,
            count=count,
            mean=float(mean.detach().cpu()),
            population_std=float(std.detach().cpu()),
            zero_variance=zero_variance,
        )

    if reward_tensor.is_floating_point():
        advantages = advantages.to(dtype=reward_tensor.dtype)
    else:
        advantages = advantages.to(dtype=torch.float32)
    return GroupAdvantage(values=advantages, statistics=statistics)


class GroupAdvantageAggregator:
    """Incremental helper for building :func:`compute_group_advantages` input."""

    def __init__(self, advantage_epsilon: float = 1e-8) -> None:
        self.advantage_epsilon = advantage_epsilon
        self.group_ids: list[GroupID] = []
        self.rewards: list[torch.Tensor] = []

    def update(self, group_ids: Any, rewards: Any) -> None:
        ids = normalize_group_ids(group_ids)
        reward_tensor = torch.as_tensor(rewards).detach().reshape(-1)
        if len(ids) != int(reward_tensor.numel()):
            raise ValueError("group_ids and rewards must have the same row count")
        self.group_ids.extend(ids)
        self.rewards.append(reward_tensor)

    def finalize(self) -> GroupAdvantage:
        if not self.rewards:
            raise RuntimeError("GroupAdvantageAggregator has no rows")
        return compute_group_advantages(
            self.group_ids,
            torch.cat(self.rewards),
            advantage_epsilon=self.advantage_epsilon,
        )


def merge_cross_replica_advantages(
    group_ids_by_shard: Sequence[Any],
    rewards_by_shard: Sequence[Any],
    advantage_epsilon: float = 1e-8,
) -> GroupAdvantage:
    """Merge irregular shard/group memberships and return per-shard slices."""

    if len(group_ids_by_shard) != len(rewards_by_shard) or not group_ids_by_shard:
        raise ValueError("provide equal non-empty sequences of shard IDs and rewards")

    all_ids: list[GroupID] = []
    reward_tensors: list[torch.Tensor] = []
    shard_sizes: list[int] = []
    for group_ids, rewards in zip(group_ids_by_shard, rewards_by_shard):
        ids = normalize_group_ids(group_ids)
        reward_tensor = torch.as_tensor(rewards).detach().reshape(-1)
        if len(ids) != int(reward_tensor.numel()):
            raise ValueError("each shard's group_ids and rewards must be row-aligned")
        all_ids.extend(ids)
        reward_tensors.append(reward_tensor)
        shard_sizes.append(int(reward_tensor.numel()))

    merged = compute_group_advantages(
        all_ids, torch.cat(reward_tensors), advantage_epsilon=advantage_epsilon
    )
    per_shard: list[torch.Tensor] = []
    offset = 0
    for size in shard_sizes:
        per_shard.append(merged.values[offset : offset + size])
        offset += size
    merged.per_shard = per_shard
    return merged


class PolicyRatio(nn.Module):
    """Differentiable ``exp(new_logp - old_logp)`` policy ratio."""

    def forward(self, new_log_probs: torch.Tensor, old_log_probs: torch.Tensor) -> torch.Tensor:
        return compute_policy_ratio(new_log_probs, old_log_probs)


def compute_policy_ratio(
    new_log_probs: torch.Tensor, old_log_probs: torch.Tensor
) -> torch.Tensor:
    return torch.exp(new_log_probs - old_log_probs.detach())


class RefPolicyKL(nn.Module):
    """Token-level reference-policy KL constraint.

    The default ``k3_unbiased`` estimator is
    ``exp(ref_logp - new_logp) - (ref_logp - new_logp) - 1``.  For samples
    from the current policy its expectation is ``KL(pi_policy || pi_ref)``.
    The reference log-probabilities are always treated as constants.
    """

    def __init__(self, estimator: str = "k3_unbiased") -> None:
        super().__init__()
        self.estimator = estimator

    def forward(
        self, new_log_probs: torch.Tensor, ref_log_probs: torch.Tensor
    ) -> torch.Tensor:
        return compute_ref_policy_kl(new_log_probs, ref_log_probs, self.estimator)


def compute_ref_policy_kl(
    new_log_probs: torch.Tensor,
    ref_log_probs: torch.Tensor,
    estimator: str = "k3_unbiased",
) -> torch.Tensor:
    reference = ref_log_probs.detach()
    if estimator == "k3_unbiased":
        log_ratio = reference - new_log_probs
        return torch.exp(log_ratio) - log_ratio - 1.0
    if estimator == "k3_new_ref":
        log_ratio = new_log_probs - reference
        return torch.exp(log_ratio) - log_ratio - 1.0
    if estimator == "token_forward_kl":
        return new_log_probs - reference
    if estimator == "none":
        return torch.zeros_like(new_log_probs)
    raise ValueError(f"unsupported KL estimator: {estimator}")


def compute_grpo_terms(
    new_log_probs: torch.Tensor,
    old_log_probs: torch.Tensor,
    ref_log_probs: torch.Tensor | None,
    response_mask: torch.Tensor,
    advantages: torch.Tensor,
    config: GRPOConfig | None = None,
) -> GRPOTerms:
    """Compute clipped GRPO surrogate and RefPolicyKL masked sums."""

    cfg = config or GRPOConfig()
    new_log_probs = torch.as_tensor(new_log_probs)
    old_log_probs = torch.as_tensor(old_log_probs).detach()
    mask = torch.as_tensor(response_mask)

    if new_log_probs.shape != old_log_probs.shape:
        raise ValueError("new and old log-probabilities must have the same shape")
    if mask.shape != new_log_probs.shape:
        raise ValueError(
            f"response_mask shape {tuple(mask.shape)} != log-prob shape {tuple(new_log_probs.shape)}"
        )

    batch_size, length = int(new_log_probs.shape[0]), int(new_log_probs.shape[1])
    advantage = _broadcast_advantages(
        advantages, batch_size, length, new_log_probs.dtype, new_log_probs.device
    )

    ratio = compute_policy_ratio(new_log_probs, old_log_probs)
    clipped_ratio = torch.clamp(
        ratio, 1.0 - cfg.clip_epsilon, 1.0 + cfg.clip_epsilon
    )
    advantage_tensor = advantage.to(dtype=new_log_probs.dtype)
    unclipped_objective = ratio * advantage_tensor
    clipped_objective = clipped_ratio * advantage_tensor
    clipped_surrogate = torch.minimum(unclipped_objective, clipped_objective)
    policy_token = -clipped_surrogate

    if ref_log_probs is None or cfg.kl_coef == 0.0 or cfg.kl_estimator == "none":
        kl_token = torch.zeros_like(new_log_probs)
    else:
        ref_tensor = torch.as_tensor(ref_log_probs)
        if ref_tensor.shape != new_log_probs.shape:
            raise ValueError("reference log-probabilities must match new log-probabilities")
        kl_token = compute_ref_policy_kl(new_log_probs, ref_tensor, cfg.kl_estimator)

    mask_float = mask.to(dtype=new_log_probs.dtype, device=new_log_probs.device)
    policy_weighted = policy_token * mask_float
    kl_weighted = kl_token * mask_float
    row_policy_sum = policy_weighted.sum(dim=-1)
    row_kl_sum = kl_weighted.sum(dim=-1)
    row_valid = mask_float.sum(dim=-1)

    if cfg.normalization == "valid_tokens":
        policy_sum = row_policy_sum.sum()
        kl_sum = row_kl_sum.sum()
        denominator = int(mask.to(torch.bool).sum().item())
    elif cfg.normalization == "trajectory_mean":
        active_rows = row_valid > 0
        safe_row_valid = row_valid.clamp_min(1.0)
        policy_sum = row_policy_sum[active_rows].div(safe_row_valid[active_rows]).sum()
        kl_sum = row_kl_sum[active_rows].div(safe_row_valid[active_rows]).sum()
        denominator = int(active_rows.sum().item())
    else:  # pragma: no cover - validated in GRPOConfig
        raise ValueError(cfg.normalization)

    return GRPOTerms(
        policy_token=policy_token,
        kl_token=kl_token,
        ratio=ratio,
        clipped_ratio=clipped_ratio,
        policy_sum=policy_sum,
        kl_sum=kl_sum,
        denominator=denominator,
    )


class _ChunkedLogProbFunction(torch.autograd.Function):
    @staticmethod
    def forward(
        ctx: Any,
        target_ids: torch.Tensor,
        vocab_size: int,
        chunk_size: int,
        logits_fn: ChunkLogitsFn,
        *graph_inputs: torch.Tensor,
    ) -> torch.Tensor:
        target_ids = target_ids.long()
        chunks = iter_vocab_chunks(vocab_size, chunk_size)
        global_logsumexp: torch.Tensor | None = None
        target_log_probits: torch.Tensor | None = None

        for chunk in chunks:
            with torch.no_grad():
                chunk_logits = logits_fn(chunk.start, chunk.end)
                if not isinstance(chunk_logits, torch.Tensor) or not chunk_logits.is_floating_point():
                    raise TypeError("chunk logits function must return a floating Tensor")
                if int(chunk_logits.shape[-1]) != chunk.width:
                    raise ValueError(
                        f"chunk {chunk.start}:{chunk.end} returned last dimension "
                        f"{chunk_logits.shape[-1]} instead of {chunk.width}"
                    )
                chunk_lse = torch.logsumexp(chunk_logits, dim=-1)
                local_target = torch.clamp(
                    target_ids - chunk.start, min=0, max=chunk.width - 1
                )
                target_logit = chunk_logits.gather(
                    -1, local_target.unsqueeze(-1)
                ).squeeze(-1)
                active = (
                    (target_ids >= chunk.start) & (target_ids < chunk.end)
                ).to(dtype=chunk_logits.dtype)
                target_logit = target_logit * active

            global_logsumexp = _merge_chunk_logsumexp(global_logsumexp, chunk_lse)
            if target_log_probits is None:
                target_log_probits = target_logit
            else:
                target_log_probits = target_log_probits + target_logit

        assert target_log_probits is not None and global_logsumexp is not None
        log_probabilities = target_log_probits - global_logsumexp

        ctx.save_for_backward(target_ids, global_logsumexp)
        ctx.logits_fn = logits_fn
        ctx.chunks = chunks
        ctx.graph_inputs = graph_inputs
        return log_probabilities

    @staticmethod
    def backward(ctx: Any, grad_log_probability: torch.Tensor | None):
        target_ids, global_lse = ctx.saved_tensors
        if grad_log_probability is None:
            grad_log_probability = torch.zeros_like(global_lse)

        graph_inputs: tuple[torch.Tensor, ...] = ctx.graph_inputs
        input_gradients: list[torch.Tensor | None] = [None] * len(graph_inputs)

        for chunk in ctx.chunks:
            with torch.enable_grad():
                chunk_logits = ctx.logits_fn(chunk.start, chunk.end)

            with torch.no_grad():
                detached_logits = chunk_logits.detach()
                chunk_probabilities = torch.softmax(detached_logits, dim=-1)
                chunk_lse = torch.logsumexp(detached_logits, dim=-1)
                chunk_mass = torch.exp(
                    chunk_lse.to(detached_logits.dtype)
                    - global_lse.to(detached_logits.dtype)
                )
                local_target = torch.clamp(
                    target_ids - chunk.start, min=0, max=chunk.width - 1
                )
                active = (
                    (target_ids >= chunk.start) & (target_ids < chunk.end)
                ).to(dtype=detached_logits.dtype)
                target_one_hot = F.one_hot(
                    local_target, num_classes=chunk.width
                ).to(dtype=detached_logits.dtype) * active.unsqueeze(-1)

                grad_chunk_logits = grad_log_probability.to(
                    detached_logits.dtype
                ).unsqueeze(-1) * (
                    target_one_hot
                    - chunk_mass.unsqueeze(-1) * chunk_probabilities
                )

            if graph_inputs:
                chunk_input_gradients = torch.autograd.grad(
                    chunk_logits,
                    graph_inputs,
                    grad_outputs=grad_chunk_logits,
                    allow_unused=True,
                    retain_graph=False,
                )
                for input_index, gradient in enumerate(chunk_input_gradients):
                    if gradient is None:
                        continue
                    if input_gradients[input_index] is None:
                        input_gradients[input_index] = gradient
                    else:
                        input_gradients[input_index] = (
                            input_gradients[input_index] + gradient
                        )
            else:
                torch.autograd.backward(chunk_logits, grad_chunk_logits)

        return (None, None, None, None, *input_gradients)


def chunked_token_log_probs(
    chunk_logits_fn: ChunkLogitsFn,
    target_ids: Any,
    vocab_size: int,
    chunk_size: int = 256,
    *,
    graph_inputs: Sequence[torch.Tensor] = (),
) -> torch.Tensor:
    """Compute selected-token log probabilities without full vocabulary tensors.

    ``chunk_logits_fn(start, end)`` must return logits shaped like
    ``target_ids.shape + (end-start,)``.  For end-to-end models pass all
    parameters that should receive gradients in ``graph_inputs``.  The custom
    backward recomputes chunks and returns exact chain-rule gradients.
    """

    target_tensor = torch.as_tensor(target_ids)
    graph_input_tuple = tuple(graph_inputs)
    return _ChunkedLogProbFunction.apply(
        target_tensor,
        int(vocab_size),
        max(1, int(chunk_size)),
        chunk_logits_fn,
        *graph_input_tuple,
    )


def chunked_token_log_probs_value(
    chunk_logits_fn: ChunkLogitsFn,
    target_ids: Any,
    vocab_size: int,
    chunk_size: int = 256,
) -> torch.Tensor:
    """Detached chunked log-likelihood for frozen reference policies."""

    target_tensor = torch.as_tensor(target_ids).long()
    chunks = iter_vocab_chunks(vocab_size, chunk_size)
    global_logsumexp: torch.Tensor | None = None
    target_logits: torch.Tensor | None = None

    with torch.no_grad():
        for chunk in chunks:
            chunk_logits = chunk_logits_fn(chunk.start, chunk.end)
            chunk_lse = torch.logsumexp(chunk_logits, dim=-1)
            global_logsumexp = _merge_chunk_logsumexp(global_logsumexp, chunk_lse)
            local_target = torch.clamp(
                target_tensor - chunk.start, min=0, max=chunk.width - 1
            )
            target_logit = chunk_logits.gather(-1, local_target.unsqueeze(-1)).squeeze(-1)
            active = (
                (target_tensor >= chunk.start) & (target_tensor < chunk.end)
            ).to(dtype=chunk_logits.dtype)
            target_logit = target_logit * active
            target_logits = target_logit if target_logits is None else target_logits + target_logit

        assert global_logsumexp is not None
        assert target_logits is not None
        return target_logits - global_logsumexp


class ChunkedGRPOPolicy(nn.Module):
    """Small CPU reference policy with a vocabulary-chunked logits protocol."""

    def __init__(
        self,
        vocab_size: int,
        hidden_size: int = 32,
        num_layers: int = 2,
        tie_word_embeddings: bool = False,
    ) -> None:
        super().__init__()
        self.vocab_size = int(vocab_size)
        self.hidden_size = int(hidden_size)
        self.embedding = nn.Embedding(self.vocab_size, self.hidden_size)
        backbone_layers: list[nn.Module] = []
        for _ in range(max(1, int(num_layers))):
            backbone_layers.append(nn.Linear(self.hidden_size, self.hidden_size))
            backbone_layers.append(nn.Tanh())
        self.backbone = nn.Sequential(*backbone_layers)
        self.lm_head = nn.Linear(self.hidden_size, self.vocab_size, bias=False)
        if tie_word_embeddings:
            self.lm_head.weight = self.embedding.weight

    def hidden_states(self, input_ids: torch.Tensor) -> torch.Tensor:
        return self.backbone(self.embedding(input_ids))

    def forward(self, input_ids: torch.Tensor) -> torch.Tensor:
        return self.lm_head(self.hidden_states(input_ids))

    def chunk_logits(
        self, input_ids: torch.Tensor, start: int, end: int
    ) -> torch.Tensor:
        hidden = self.hidden_states(input_ids)
        return F.linear(hidden, self.lm_head.weight[start:end])


def _make_chunk_logits_fn(
    policy: Any, context_ids: torch.Tensor
) -> ChunkLogitsFn:
    if hasattr(policy, "chunk_logits") and callable(policy.chunk_logits):
        def chunk_logits_fn(start: int, end: int) -> torch.Tensor:
            return policy.chunk_logits(context_ids, start, end)
        return chunk_logits_fn

    if isinstance(policy, nn.Module):
        head = getattr(policy, "lm_head", None)
        if head is None:
            head = getattr(policy, "output_layer", None)
        if head is None:
            head = getattr(policy, "language_model_head", None)
        backbone = getattr(policy, "backbone", None)
        if backbone is None:
            backbone = getattr(policy, "transformer", None)
        if backbone is None:
            backbone = getattr(policy, "model", None)

        if isinstance(head, nn.Linear) and backbone is not None:
            hidden = backbone(context_ids)
            if isinstance(hidden, (tuple, list)):
                hidden = hidden[0]
            elif hasattr(hidden, "last_hidden_state"):
                hidden = hidden.last_hidden_state
            head_weight = head.weight

            def chunk_logits_fn(start: int, end: int) -> torch.Tensor:
                return F.linear(hidden, head_weight[start:end])
            return chunk_logits_fn

    if callable(policy):
        def chunk_logits_fn(start: int, end: int) -> torch.Tensor:
            try:
                return policy(context_ids, vocab_slice=slice(start, end))
            except TypeError:
                return policy(context_ids, vocab_start=start, vocab_end=end)
        return chunk_logits_fn

    raise TypeError(
        "policy must expose chunk_logits(input_ids, start, end), a backbone + "
        "lm_head(Linear), or a callable accepting vocab_slice/vocab_start/end"
    )


def chunked_sequence_log_probs(
    policy: Any,
    input_ids: Any,
    *,
    target_ids: Any = None,
    vocab_size: int | None = None,
    chunk_size: int = 256,
    shift: int = 1,
    graph_inputs: Sequence[torch.Tensor] | None = None,
    differentiable: bool = True,
) -> torch.Tensor:
    """Compute shifted next-token log probabilities with vocabulary chunks."""

    sequence_ids = torch.as_tensor(input_ids)
    if target_ids is None:
        shift = int(shift)
        if shift > 0:
            context_ids = sequence_ids[..., :-shift]
            target_tensor = sequence_ids[..., shift:]
        else:
            context_ids = sequence_ids
            target_tensor = sequence_ids
    else:
        context_ids = sequence_ids
        target_tensor = torch.as_tensor(target_ids)

    if vocab_size is None:
        vocab_size = getattr(policy, "vocab_size", None)
        if vocab_size is None and hasattr(policy, "lm_head"):
            vocab_size = getattr(policy.lm_head, "out_features", None)
    if vocab_size is None:
        raise ValueError("vocab_size is required when policy does not declare it")

    chunk_logits_fn = _make_chunk_logits_fn(policy, context_ids)
    if graph_inputs is None and isinstance(policy, nn.Module) and differentiable:
        graph_inputs = tuple(
            parameter for parameter in policy.parameters() if parameter.requires_grad
        )

    if differentiable:
        return chunked_token_log_probs(
            chunk_logits_fn,
            target_tensor,
            int(vocab_size),
            int(chunk_size),
            graph_inputs=() if graph_inputs is None else graph_inputs,
        )
    return chunked_token_log_probs_value(
        chunk_logits_fn, target_tensor, int(vocab_size), int(chunk_size)
    )


def _coerce_shard(shard: GRPOShard | Mapping[str, Any]) -> GRPOShard:
    if isinstance(shard, GRPOShard):
        return shard
    if not isinstance(shard, Mapping):
        raise TypeError("each shard must be a GRPOShard or a mapping")

    def first_present(*names: str) -> Any:
        for name in names:
            if name in shard:
                return shard[name]
        return None

    return GRPOShard(
        group_ids=first_present("group_ids", "prompt_group_ids", "PromptGroupID", "prompt_group_id"),
        rewards=first_present("rewards", "reward", "Reward"),
        response_mask=first_present("response_mask", "ResponseMask", "response_masks", "mask"),
        input_ids=first_present("input_ids", "input_ids", "tokens"),
        target_ids=first_present("target_ids", "labels", "targets"),
        new_log_probs=first_present(
            "new_log_probs", "new_logps", "policy_log_probs", "current_log_probs"
        ),
        old_log_probs=first_present(
            "old_log_probs", "old_logps", "behavior_log_probs", "old_log_probabilities"
        ),
        ref_log_probs=first_present(
            "ref_log_probs", "ref_logps", "reference_log_probs", "ref_log_probabilities"
        ),
        policy=first_present("policy", "policy_model", "model"),
        ref_policy=first_present("ref_policy", "ref_model", "reference_model"),
        vocab_size=first_present("vocab_size", "vocabulary_size"),
        chunk_size=first_present("chunk_size", "vocab_chunk_size", "VocabChunk"),
        mask_shift=first_present("mask_shift", "shift"),
        pad_token_id=first_present("pad_token_id", "padding_token_id"),
    )


class CrossReplicaGRPO(nn.Module):
    """Coordinator that aligns group statistics and global token normalization.

    Use :meth:`forward` with a sequence of shards.  The same policy module may
    be shared by all shards; the returned scalar graph contains every chunked
    path and one ``loss.backward()`` produces the full-batch-equivalent
    parameter and embedding gradients.
    """

    def __init__(
        self,
        policy: Any = None,
        ref_policy: Any = None,
        config: GRPOConfig | None = None,
        **config_overrides: Any,
    ) -> None:
        super().__init__()
        self.policy = policy
        self.ref_policy = ref_policy
        if config is None:
            valid_fields = {item.name for item in fields(GRPOConfig)}
            config_kwargs = {
                key: value for key, value in config_overrides.items() if key in valid_fields
            }
            self.config = GRPOConfig(**config_kwargs)
        else:
            self.config = config

    def build_plan(self, shards: Sequence[GRPOShard | Mapping[str, Any]]) -> list[GRPOShard]:
        normalized = [_coerce_shard(shard) for shard in shards]
        if not normalized:
            raise ValueError("at least one replica/micro-batch shard is required")
        return normalized

    def aggregate_advantages(self, shards: Sequence[GRPOShard]) -> GroupAdvantage:
        return merge_cross_replica_advantages(
            [shard.group_ids for shard in shards],
            [shard.rewards for shard in shards],
            advantage_epsilon=self.config.advantage_epsilon,
        )

    def _resolve_new_log_probs(self, shard: GRPOShard) -> torch.Tensor:
        if shard.new_log_probs is not None:
            return torch.as_tensor(shard.new_log_probs)
        policy = shard.policy if shard.policy is not None else self.policy
        if policy is None:
            raise ValueError(
                "shard has no new_log_probs and CrossReplicaGRPO has no policy model"
            )
        chunk_size = shard.chunk_size or self.config.vocab_chunk_size
        vocab_size = shard.vocab_size or self.config.vocab_size
        return chunked_sequence_log_probs(
            policy,
            shard.input_ids,
            target_ids=shard.target_ids,
            vocab_size=vocab_size,
            chunk_size=chunk_size,
            shift=1,
            differentiable=True,
        )

    def _resolve_ref_log_probs(self, shard: GRPOShard) -> torch.Tensor | None:
        if shard.ref_log_probs is not None:
            return torch.as_tensor(shard.ref_log_probs).detach()
        ref_policy = shard.ref_policy if shard.ref_policy is not None else self.ref_policy
        if ref_policy is None or self.config.kl_coef == 0.0:
            return None
        chunk_size = shard.chunk_size or self.config.vocab_chunk_size
        vocab_size = shard.vocab_size or self.config.vocab_size
        return chunked_sequence_log_probs(
            ref_policy,
            shard.input_ids,
            target_ids=shard.target_ids,
            vocab_size=vocab_size,
            chunk_size=chunk_size,
            shift=1,
            differentiable=False,
        )

    def compute_shard_result(
        self,
        index: int,
        shard: GRPOShard,
        advantages: torch.Tensor,
    ) -> ShardGRPOResult:
        new_log_probs = self._resolve_new_log_probs(shard)
        if shard.old_log_probs is not None:
            old_log_probs = torch.as_tensor(shard.old_log_probs)
        else:
            old_log_probs = new_log_probs.detach()
        ref_log_probs = self._resolve_ref_log_probs(shard)

        target_for_padding = shard.target_ids
        if target_for_padding is None and shard.input_ids is not None:
            input_ids = torch.as_tensor(shard.input_ids)
            shift = int(shard.mask_shift if shard.mask_shift is not None else self.config.mask_shift)
            sequence_shift = int(input_ids.shape[-1] - new_log_probs.shape[-1])
            if sequence_shift > 0:
                target_for_padding = input_ids[..., sequence_shift:]
            elif sequence_shift == 0:
                target_for_padding = input_ids

        mask = align_response_mask(
            shard.response_mask,
            new_log_probs.shape,
            shift=int(
                shard.mask_shift
                if shard.mask_shift is not None
                else self.config.mask_shift
            ),
            pad_token_id=shard.pad_token_id,
            target_ids=target_for_padding,
        )
        terms = compute_grpo_terms(
            new_log_probs=new_log_probs,
            old_log_probs=old_log_probs,
            ref_log_probs=ref_log_probs,
            response_mask=mask,
            advantages=advantages,
            config=self.config,
        )
        return ShardGRPOResult(
            index=index,
            group_ids=normalize_group_ids(shard.group_ids),
            advantages=advantages.detach(),
            mask=mask,
            new_log_probs=new_log_probs,
            old_log_probs=old_log_probs.detach(),
            ref_log_probs=ref_log_probs,
            terms=terms,
        )

    def forward(
        self,
        shards: Sequence[GRPOShard | Mapping[str, Any]],
        policy: Any = None,
        ref_policy: Any = None,
    ) -> GRPOResult:
        if policy is not None:
            self.policy = policy
        if ref_policy is not None:
            self.ref_policy = ref_policy

        if isinstance(shards, (GRPOShard, Mapping)):
            shards = [shards]
        normalized_shards = self.build_plan(shards)
        group_advantage = self.aggregate_advantages(normalized_shards)
        if len(group_advantage.per_shard) != len(normalized_shards):
            raise RuntimeError("internal error: missing per-shard advantages")

        shard_results: list[ShardGRPOResult] = []
        for index, shard in enumerate(normalized_shards):
            shard_results.append(
                self.compute_shard_result(
                    index, shard, group_advantage.per_shard[index]
                )
            )

        policy_sum = shard_results[0].terms.policy_sum
        kl_sum = shard_results[0].terms.kl_sum
        denominator = int(shard_results[0].terms.denominator)
        for result in shard_results[1:]:
            policy_sum = policy_sum + result.terms.policy_sum
            kl_sum = kl_sum + result.terms.kl_sum
            denominator += int(result.terms.denominator)

        global_denominator = policy_sum.new_tensor(float(max(denominator, 1)))
        token_loss = policy_sum / global_denominator
        ref_policy_kl = kl_sum / global_denominator
        loss = token_loss + float(self.config.kl_coef) * ref_policy_kl

        all_group_ids: list[GroupID] = []
        for result in shard_results:
            all_group_ids.extend(result.group_ids)

        return GRPOResult(
            loss=loss,
            token_loss=token_loss,
            ref_policy_kl=ref_policy_kl,
            advantages=group_advantage.values,
            group_ids=all_group_ids,
            group_statistics=group_advantage.statistics,
            valid_tokens=denominator,
            policy_sum=policy_sum,
            kl_sum=kl_sum,
            shards=shard_results,
            config=self.config,
        )


CrossReplicaGRPOLoss = CrossReplicaGRPO
DistributedGRPOLoss = CrossReplicaGRPO


def cross_replica_grpo_loss(
    replicas: Sequence[GRPOShard | Mapping[str, Any]] | None = None,
    policy: Any = None,
    ref_policy: Any = None,
    *,
    shards: Sequence[GRPOShard | Mapping[str, Any]] | None = None,
    config: GRPOConfig | None = None,
    **config_overrides: Any,
) -> GRPOResult:
    """Functional entry point for the cross-replica GRPO objective."""

    selected_shards = shards if shards is not None else replicas
    if selected_shards is None:
        raise TypeError("cross_replica_grpo_loss requires replicas/shards")
    engine = CrossReplicaGRPO(
        policy=policy,
        ref_policy=ref_policy,
        config=config,
        **config_overrides,
    )
    return engine(selected_shards)


def grpo_loss(
    replicas: Sequence[GRPOShard | Mapping[str, Any]] | None = None,
    policy: Any = None,
    ref_policy: Any = None,
    *,
    shards: Sequence[GRPOShard | Mapping[str, Any]] | None = None,
    config: GRPOConfig | None = None,
    **config_overrides: Any,
) -> GRPOResult:
    """Alias for :func:`cross_replica_grpo_loss`."""

    return cross_replica_grpo_loss(
        replicas=replicas,
        policy=policy,
        ref_policy=ref_policy,
        shards=shards,
        config=config,
        **config_overrides,
    )


cross_replica_grpo = cross_replica_grpo_loss
chunked_vocab_log_probs = chunked_token_log_probs
chunked_vocab_log_likelihood = chunked_token_log_probs


def clone_module_gradients(module: nn.Module) -> dict[str, torch.Tensor]:
    """Clone all parameter gradients, returning empty tensors for None grads."""

    gradients: dict[str, torch.Tensor] = {}
    for name, parameter in module.named_parameters():
        gradients[name] = (
            parameter.grad.detach().clone()
            if parameter.grad is not None
            else torch.zeros_like(parameter)
        )
    return gradients


def aggregate_replica_gradients(
    replica_models: Sequence[nn.Module],
    *,
    reduction: str = "sum",
    destination: nn.Module | None = None,
) -> dict[str, torch.Tensor]:
    """Merge identical replica parameter gradients for alignment checks.

    Use ``reduction="sum"`` when each replica contributed a disjoint shard and
    every shard loss was scaled by the same global token denominator.  Use
    ``"mean"`` for ordinary data-parallel averaging.
    """

    if not replica_models:
        raise ValueError("at least one replica model is required")
    if reduction not in ("sum", "mean"):
        raise ValueError("reduction must be 'sum' or 'mean'")

    reference_names = [name for name, _ in replica_models[0].named_parameters()]
    aggregated: dict[str, torch.Tensor] = {}
    for name in reference_names:
        gradient_list: list[torch.Tensor | None] = []
        for model in replica_models:
            parameters = dict(model.named_parameters())
            if name not in parameters:
                raise KeyError(f"parameter {name!r} missing from a replica model")
            gradient_list.append(parameters[name].grad)

        present = [gradient for gradient in gradient_list if gradient is not None]
        if not present:
            aggregated[name] = None  # type: ignore[assignment]
            continue
        merged = present[0].detach().clone()
        for gradient in present[1:]:
            merged = merged + gradient.detach()
        if reduction == "mean":
            merged = merged / float(len(replica_models))
        aggregated[name] = merged

    if destination is not None:
        destination_parameters = dict(destination.named_parameters())
        for name, gradient in aggregated.items():
            if name not in destination_parameters:
                raise KeyError(f"destination missing parameter {name!r}")
            destination_parameters[name].grad = (
                gradient.clone() if gradient is not None else None
            )
    return aggregated
