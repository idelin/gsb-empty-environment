"""Streaming VocabParallel cross-entropy and Z-loss for CPU PyTorch."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any, Optional, Sequence

import torch
from torch import Tensor
import torch.nn as nn


__all__ = [
    "VocabParallelLoss",
    "VocabParallelCrossEntropyLoss",
    "VocabParallelCrossEntropy",
    "VocabParallelLossAccumulator",
    "split_vocab_sizes",
    "count_valid_targets",
    "vocab_parallel_loss",
    "vocab_parallel_cross_entropy",
]


@dataclass(frozen=True)
class _LossConfig:
    ignore_index: int
    label_smoothing: float
    z_loss_weight: float
    reduction: str


@dataclass
class _Plan:
    num_tokens: int
    hidden_dim: int
    vocab_size: int
    sizes: tuple[int, ...]
    offsets: tuple[int, ...]
    valid: Tensor
    valid_count: int
    target_shard: Tensor
    target_local: Tensor
    shard_rows: tuple[Tensor, ...]


def split_vocab_sizes(vocab_size: int, num_shards: int) -> tuple[int, ...]:
    """Split a vocabulary into positive, as-uniform-as-possible shards."""
    if isinstance(vocab_size, bool) or not isinstance(vocab_size, int):
        raise TypeError("vocab_size must be an integer")
    if isinstance(num_shards, bool) or not isinstance(num_shards, int):
        raise TypeError("num_shards must be an integer")
    if vocab_size <= 0:
        raise ValueError("vocab_size must be positive")
    if num_shards <= 0:
        raise ValueError("num_shards must be positive")
    if vocab_size < num_shards:
        raise ValueError("Every vocabulary shard must have at least one token")

    base, remainder = divmod(vocab_size, num_shards)
    return tuple(base + (1 if shard_id < remainder else 0) for shard_id in range(num_shards))


def count_valid_targets(targets: Tensor, ignore_index: int = -100) -> int:
    """Count target tokens that participate in a loss."""
    if not isinstance(targets, Tensor):
        targets = torch.as_tensor(targets)
    return int((targets != ignore_index).sum().item())


def _validate_config(config: _LossConfig) -> None:
    if not isinstance(config.ignore_index, int):
        raise TypeError("ignore_index must be an integer")
    if not 0.0 <= float(config.label_smoothing) <= 1.0:
        raise ValueError("label_smoothing must be in [0, 1]")
    if float(config.z_loss_weight) < 0.0:
        raise ValueError("z_loss_weight must be non-negative")
    if config.reduction not in ("mean", "sum"):
        raise ValueError("reduction must be 'mean' or 'sum'")


def _build_plan(
    targets_flat: Tensor,
    valid: Tensor,
    sizes: Sequence[int],
    ignore_index: int,
) -> _Plan:
    num_tokens = int(targets_flat.numel())
    offsets = [0]
    for size in sizes:
        offsets.append(offsets[-1] + int(size))
    vocab_size = offsets[-1]

    if bool(valid.any()):
        valid_targets = targets_flat[valid]
        if bool((valid_targets < 0).any() or (valid_targets >= vocab_size).any()):
            raise ValueError(
                f"Target ids must be in [0, {vocab_size}); ignore_index={ignore_index} "
                "may be outside that range."
            )

    device = targets_flat.device
    target_shard = torch.full((num_tokens,), -1, dtype=torch.long, device=device)
    target_local = torch.zeros((num_tokens,), dtype=torch.long, device=device)
    shard_rows: list[Tensor] = []

    start = 0
    for shard_id, size in enumerate(sizes):
        end = start + size
        mask = valid & (targets_flat >= start) & (targets_flat < end)
        rows = torch.nonzero(mask, as_tuple=False).flatten()
        shard_rows.append(rows)
        if rows.numel() > 0:
            target_values = targets_flat[rows]
            target_shard[rows] = shard_id
            target_local[rows] = target_values - start
        start = end

    return _Plan(
        num_tokens=num_tokens,
        hidden_dim=None,  # type: ignore[arg-type]
        vocab_size=vocab_size,
        sizes=tuple(int(size) for size in sizes),
        offsets=tuple(offsets),
        valid=valid,
        valid_count=int(valid.sum().item()),
        target_shard=target_shard,
        target_local=target_local,
        shard_rows=tuple(shard_rows),
    )


def _math_dtype(hidden: Tensor, weights: Sequence[Tensor]) -> torch.dtype:
    if hidden.dtype == torch.float64 or any(weight.dtype == torch.float64 for weight in weights):
        return torch.float64
    return torch.float32


def _coerce_shard_weight(shard: object) -> Tensor:
    if isinstance(shard, nn.Module):
        weight = getattr(shard, "weight", None)
        if not isinstance(weight, Tensor):
            raise TypeError("A vocabulary shard module must expose a Tensor 'weight'")
        return weight
    if isinstance(shard, Tensor):
        return shard
    return torch.as_tensor(shard)


def _safe_shard_logits(hidden: Tensor, weight: Tensor) -> Tensor:
    logits = torch.matmul(hidden, weight.transpose(0, 1))
    if logits.dtype != torch.float64 and not bool(torch.isfinite(logits).all()):
        return torch.matmul(hidden.to(torch.float64), weight.to(torch.float64).transpose(0, 1))
    return logits


def _forward_loss(
    hidden: Tensor,
    targets: Tensor,
    weights: Sequence[Tensor],
    config: _LossConfig,
) -> tuple[Tensor, dict[str, object]]:
    if not hidden.is_floating_point():
        raise TypeError("hidden states must be floating point tensors")
    if not targets.is_integer():
        raise TypeError("targets must be integer tensors")
    if hidden.ndim < 2:
        raise ValueError("hidden states must have shape [..., hidden_size]")
    if targets.shape != hidden.shape[:-1]:
        raise ValueError(
            f"targets shape {tuple(targets.shape)} must match hidden leading shape "
            f"{tuple(hidden.shape[:-1])}"
        )
    if len(weights) == 0:
        raise ValueError("at least one vocabulary shard is required")

    hidden_device = hidden.device
    if targets.device != hidden_device:
        targets = targets.to(hidden_device)

    hidden_dim = int(hidden.shape[-1])
    sizes: list[int] = []
    for shard_id, weight in enumerate(weights):
        if weight.ndim != 2:
            raise ValueError(f"shard {shard_id} weight must have shape [vocab_width, hidden_size]")
        if int(weight.shape[1]) != hidden_dim:
            raise ValueError(
                f"shard {shard_id} hidden dimension {int(weight.shape[1])} does not match "
                f"hidden dimension {hidden_dim}"
            )
        width = int(weight.shape[0])
        if width <= 0:
            raise ValueError(f"shard {shard_id} vocabulary width must be positive")
        if weight.device != hidden_device:
            raise ValueError(f"shard {shard_id} weight is on {weight.device}, expected {hidden_device}")
        if not weight.is_floating_point():
            raise TypeError(f"shard {shard_id} weight must be floating point")
        sizes.append(width)

    hidden_flat = hidden.reshape(-1, hidden_dim)
    targets_flat = targets.reshape(-1)
    valid = targets_flat != config.ignore_index
    plan = _build_plan(targets_flat, valid, sizes, config.ignore_index)
    plan.hidden_dim = hidden_dim

    math_dtype = _math_dtype(hidden, weights)
    state: dict[str, object] = {
        "plan": plan,
        "config": config,
        "math_dtype": math_dtype,
        "empty": plan.valid_count == 0,
    }

    if plan.valid_count == 0:
        return torch.zeros((), device=hidden_device, dtype=hidden.dtype), state

    hidden_math = hidden_flat.to(math_dtype)
    target_logits = torch.zeros(plan.num_tokens, device=hidden_device, dtype=math_dtype)
    local_maxima: list[Tensor] = []
    local_log_partitions: list[Tensor] = []
    local_shifted_sums: list[Tensor] = []

    for shard_id, weight in enumerate(weights):
        width = plan.sizes[shard_id]
        weight_math = weight.to(math_dtype)
        logits = _safe_shard_logits(hidden_math, weight_math)

        local_max = logits.amax(dim=1)
        shifted = logits - local_max.unsqueeze(1)
        local_log_partition = torch.log(torch.exp(shifted).sum(dim=1))
        local_shifted_sum = shifted.sum(dim=1).to(torch.float64)

        rows = plan.shard_rows[shard_id]
        if rows.numel() > 0:
            selected = logits[rows, plan.target_local[rows]]
            target_logits[rows] = selected.to(target_logits.dtype)

        local_maxima.append(local_max)
        local_log_partitions.append(local_log_partition)
        local_shifted_sums.append(local_shifted_sum)

    global_max = torch.stack(local_maxima, dim=1).amax(dim=1)
    partition_terms: list[Tensor] = []
    shifted_total = torch.zeros(plan.num_tokens, dtype=torch.float64, device=hidden_device)

    for shard_id in range(len(weights)):
        width = plan.sizes[shard_id]
        max_difference = local_maxima[shard_id].to(torch.float64) - global_max.to(torch.float64)
        shifted_total = shifted_total + local_shifted_sums[shard_id] + float(width) * max_difference
        partition_terms.append(
            max_difference + local_log_partitions[shard_id].to(torch.float64)
        )

    log_normalizer = torch.logsumexp(torch.stack(partition_terms, dim=1), dim=1)
    log_normalizer = torch.clamp_min(log_normalizer, 0.0)
    log_partition = global_max.to(torch.float64) + log_normalizer

    smoothing = float(config.label_smoothing)
    valid_float = plan.valid.to(torch.float64)
    mean_log_probability = shifted_total / float(plan.vocab_size) - log_normalizer
    target_log_probability = target_logits.to(torch.float64) - log_partition
    cross_entropy = (
        -(1.0 - smoothing) * target_log_probability
        - smoothing * mean_log_probability
    )
    token_loss = cross_entropy
    z_weight = float(config.z_loss_weight)
    if z_weight != 0.0:
        token_loss = token_loss + z_weight * log_partition * log_partition

    total_loss = (token_loss * valid_float).sum()
    if config.reduction == "mean":
        total_loss = total_loss / float(plan.valid_count)

    loss = total_loss.to(hidden.dtype)
    state.update(
        global_max=global_max,
        log_normalizer=log_normalizer,
        log_partition=log_partition,
    )
    return loss, state


@torch.no_grad()
def _backward_loss(
    hidden: Tensor,
    weights: Sequence[Tensor],
    state: dict[str, object],
    grad_output: Optional[Tensor],
) -> tuple[Tensor, tuple[Tensor, ...]]:
    plan = state["plan"]  # type: ignore[assignment]
    config = state["config"]  # type: ignore[assignment]
    math_dtype = state["math_dtype"]  # type: ignore[assignment]
    device = hidden.device

    if state.get("empty", False):
        grad_hidden = torch.zeros_like(hidden)
        grad_weights = tuple(torch.zeros_like(weight) for weight in weights)
        if grad_output is not None:
            grad_hidden = grad_hidden * grad_output.to(grad_hidden.dtype)
            grad_weights = tuple(
                grad_weight * grad_output.to(grad_weight.dtype)
                for grad_weight in grad_weights
            )
        return grad_hidden, grad_weights

    hidden_dim = int(hidden.shape[-1])
    num_tokens = int(hidden.numel() // hidden_dim)
    hidden_flat = hidden.reshape(num_tokens, hidden_dim)
    hidden_math = hidden_flat.to(math_dtype)

    global_max: Tensor = state["global_max"]  # type: ignore[assignment]
    log_normalizer: Tensor = state["log_normalizer"]  # type: ignore[assignment]
    log_partition: Tensor = state["log_partition"]  # type: ignore[assignment]
    grad_dtype = global_max.dtype

    grad_hidden_accumulator = torch.zeros(
        (num_tokens, hidden_dim), dtype=grad_dtype, device=device
    )

    inv_reduction = (
        1.0 / float(plan.valid_count) if config.reduction == "mean" else 1.0
    )
    smoothing = float(config.label_smoothing)
    uniform_target = smoothing / float(plan.vocab_size)
    target_extra = 1.0 - smoothing
    partition_coefficient_scale = 2.0 * float(config.z_loss_weight)

    grad_weights: list[Tensor] = []
    for shard_id, weight in enumerate(weights):
        weight_math = weight.to(math_dtype)
        grad_logits = _safe_shard_logits(hidden_math, weight_math).to(grad_dtype)

        grad_logits.sub_(global_max.unsqueeze(1))
        torch.clamp_max_(grad_logits, max=0.0, out=grad_logits)
        grad_logits.sub_(log_normalizer.to(grad_dtype).unsqueeze(1))
        grad_logits.exp_()

        partition_coefficient = (
            1.0 + partition_coefficient_scale * log_partition
        ).to(grad_dtype)
        grad_logits.mul_(partition_coefficient.unsqueeze(1))
        grad_logits.sub_(uniform_target)

        rows = plan.shard_rows[shard_id]
        if rows.numel() > 0:
            grad_logits[rows, plan.target_local[rows]] -= target_extra

        grad_logits[~plan.valid] = 0.0
        grad_logits.mul_(inv_reduction)

        weight_for_grad = weight_math.to(grad_dtype)
        hidden_for_grad = hidden_math.to(grad_dtype)

        grad_hidden_shard = torch.matmul(grad_logits, weight_for_grad)
        grad_weight_shard = torch.matmul(grad_logits.t(), hidden_for_grad)
        grad_hidden_accumulator.add_(grad_hidden_shard)
        grad_weights.append(grad_weight_shard.to(weight.dtype))

    grad_hidden = grad_hidden_accumulator.reshape(hidden.shape).to(hidden.dtype)

    if grad_output is not None:
        output_scale = grad_output.to(grad_hidden.dtype)
        grad_hidden = grad_hidden * output_scale
        grad_weights = tuple(
            grad_weight * grad_output.to(grad_weight.dtype)
            for grad_weight in grad_weights
        )

    return grad_hidden, tuple(grad_weights)


class _VocabParallelLossFunction(torch.autograd.Function):
    @staticmethod
    def forward(  # type: ignore[override]
        ctx: torch.autograd.function.FunctionCtx,
        hidden: Tensor,
        targets: Tensor,
        config: _LossConfig,
        *weights: Tensor,
    ) -> Tensor:
        loss, state = _forward_loss(hidden, targets, weights, config)
        ctx.state = state  # type: ignore[attr-defined]
        ctx.save_for_backward(hidden, targets, *weights)
        return loss

    @staticmethod
    def backward(  # type: ignore[override]
        ctx: torch.autograd.function.FunctionCtx,
        grad_output: Optional[Tensor],
    ) -> tuple[Optional[Tensor], Optional[Tensor], None, ...]:
        hidden, _targets, *weights = ctx.saved_tensors
        grad_hidden, grad_weights = _backward_loss(
            hidden, tuple(weights), ctx.state, grad_output  # type: ignore[attr-defined]
        )
        return (grad_hidden, None, None, *grad_weights)


def vocab_parallel_loss(
    hidden: Tensor,
    shard_weights: Optional[Sequence[Tensor]] = None,
    targets: Optional[Tensor] = None,
    ignore_index: int = -100,
    label_smoothing: float = 0.0,
    z_loss_weight: float = 0.0,
    reduction: str = "mean",
    weight_layout: str = "vocab_rows",
    labels: Optional[Tensor] = None,
    target: Optional[Tensor] = None,
    weight_shards: Optional[Sequence[Tensor]] = None,
    **aliases: Any,
) -> Tensor:
    """Compute the streaming VocabParallel loss and attach manual gradients.

    ``shard_weights`` is a sequence of tensors with shape
    ``[vocab_shard_width, hidden_size]``. Targets use global vocabulary ids.
    No tensor with the complete vocabulary dimension is created.

    The canonical positional order is ``(hidden, shard_weights, targets)``.
    The common ``(hidden, targets, shard_weights)`` order and ``labels`` /
    ``weight_shards`` keywords are also accepted.
    """
    if not isinstance(hidden, Tensor):
        hidden = torch.as_tensor(hidden)
    if labels is not None and targets is None:
        targets = labels
    if target is not None and targets is None:
        targets = target
    if weight_shards is not None and shard_weights is None:
        shard_weights = weight_shards

    z_loss_aliases = (
        "z_loss",
        "zloss_weight",
        "zloss",
        "z_loss_scale",
        "lse_square_scale",
        "lse_square_scale_for_zloss",
        "z_loss_coefficient",
    )
    for alias in z_loss_aliases:
        if alias in aliases and float(z_loss_weight) == 0.0:
            z_loss_weight = float(aliases[alias])

    if shard_weights is None or targets is None:
        raise TypeError(
            "vocab_parallel_loss requires hidden, shard_weights and targets/labels"
        )

    if isinstance(shard_weights, Tensor) and shard_weights.is_integer():
        targets, shard_weights = shard_weights, targets

    if not isinstance(targets, Tensor):
        targets = torch.as_tensor(targets)
    weights = tuple(_coerce_shard_weight(weight) for weight in shard_weights)
    if weight_layout == "vocab_columns":
        weights = tuple(weight.transpose(0, 1) for weight in weights)
    elif weight_layout != "vocab_rows":
        raise ValueError("weight_layout must be 'vocab_rows' or 'vocab_columns'")

    config = _LossConfig(
        ignore_index=int(ignore_index),
        label_smoothing=float(label_smoothing),
        z_loss_weight=float(z_loss_weight),
        reduction=reduction,
    )
    _validate_config(config)
    return _VocabParallelLossFunction.apply(hidden, targets, config, *weights)


vocab_parallel_cross_entropy = vocab_parallel_loss


class VocabParallelLoss(nn.Module):
    """Module wrapper around :func:`vocab_parallel_loss`."""

    def __init__(
        self,
        shard_weights: Optional[Sequence[Tensor] | nn.ModuleList] = None,
        *,
        ignore_index: int = -100,
        label_smoothing: float = 0.0,
        z_loss_weight: float = 0.0,
        reduction: str = "mean",
        weight_layout: str = "vocab_rows",
        vocab_size: Optional[int] = None,
        hidden_size: Optional[int] = None,
        num_shards: Optional[int] = None,
        dtype: Optional[torch.dtype] = None,
        device: Optional[torch.device | str] = None,
    ) -> None:
        super().__init__()
        self.ignore_index = int(ignore_index)
        self.label_smoothing = float(label_smoothing)
        self.z_loss_weight = float(z_loss_weight)
        self.reduction = reduction
        self.weight_layout = weight_layout

        if shard_weights is None:
            if vocab_size is None or hidden_size is None or num_shards is None:
                shard_weights = []
            else:
                sizes = split_vocab_sizes(int(vocab_size), int(num_shards))
                factory_dtype = dtype or torch.float32
                shard_weights = [
                    nn.Parameter(
                        torch.zeros(
                            (size, int(hidden_size)),
                            dtype=factory_dtype,
                            device=device,
                        )
                    )
                    for size in sizes
                ]

        if isinstance(shard_weights, nn.ModuleList):
            self.shard_weights = shard_weights
        else:
            parameters = nn.ParameterList()
            for weight in shard_weights:
                weight_tensor = _coerce_shard_weight(weight)
                if isinstance(weight_tensor, nn.Parameter):
                    parameters.append(weight_tensor)
                else:
                    requires_grad = bool(getattr(weight_tensor, "requires_grad", True))
                    parameters.append(nn.Parameter(weight_tensor, requires_grad=requires_grad))
            self.shard_weights = parameters

        _validate_config(
            _LossConfig(
                ignore_index=self.ignore_index,
                label_smoothing=self.label_smoothing,
                z_loss_weight=self.z_loss_weight,
                reduction=self.reduction,
            )
        )

    @classmethod
    def from_vocab_size(
        cls,
        vocab_size: int,
        hidden_size: int,
        num_shards: int,
        *,
        ignore_index: int = -100,
        label_smoothing: float = 0.0,
        z_loss_weight: float = 0.0,
        reduction: str = "mean",
        dtype: Optional[torch.dtype] = None,
        device: Optional[torch.device | str] = None,
    ) -> "VocabParallelLoss":
        return cls(
            vocab_size=vocab_size,
            hidden_size=hidden_size,
            num_shards=num_shards,
            ignore_index=ignore_index,
            label_smoothing=label_smoothing,
            z_loss_weight=z_loss_weight,
            reduction=reduction,
            dtype=dtype,
            device=device,
        )

    def forward(
        self,
        hidden_states: Tensor,
        targets: Tensor,
        shard_weights: Optional[Sequence[Tensor]] = None,
    ) -> Tensor:
        weights = list(self.shard_weights) if shard_weights is None else list(shard_weights)
        return vocab_parallel_loss(
            hidden_states,
            weights,
            targets,
            ignore_index=self.ignore_index,
            label_smoothing=self.label_smoothing,
            z_loss_weight=self.z_loss_weight,
            reduction=self.reduction,
            weight_layout=self.weight_layout,
        )


VocabParallelCrossEntropy = VocabParallelLoss
VocabParallelCrossEntropyLoss = VocabParallelLoss


class VocabParallelLossAccumulator:
    """Accumulate microbatch losses with token-count-aware scaling."""

    def __init__(
        self,
        loss_fn: Optional[VocabParallelLoss] = None,
        *,
        ignore_index: int = -100,
        label_smoothing: float = 0.0,
        z_loss_weight: float = 0.0,
        accumulation_steps: Optional[int] = None,
        total_valid_tokens: Optional[int] = None,
    ) -> None:
        if loss_fn is None:
            raise ValueError("loss_fn must be a VocabParallelLoss with shard weights")
        self.loss_fn = loss_fn
        self.ignore_index = int(loss_fn.ignore_index)
        self.accumulation_steps = accumulation_steps
        self.total_valid_tokens = (
            int(total_valid_tokens) if total_valid_tokens is not None else None
        )
        self.microbatch_count = 0
        self.valid_token_count = 0
        self.accumulated_loss = 0.0

    def add(
        self,
        hidden_states: Tensor,
        targets: Tensor,
        *,
        backward: bool = True,
    ) -> tuple[Tensor, int]:
        valid_count = count_valid_targets(targets, self.ignore_index)
        self.valid_token_count += valid_count
        self.microbatch_count += 1

        loss = self.loss_fn(hidden_states, targets)
        if self.total_valid_tokens is not None:
            scale = float(valid_count) / float(self.total_valid_tokens)
        elif self.accumulation_steps is not None:
            scale = 1.0 / float(self.accumulation_steps)
        else:
            scale = 1.0

        scaled_loss = loss * scale
        if backward:
            scaled_loss.backward()
        self.accumulated_loss += float(scaled_loss.detach().item())
        return scaled_loss, valid_count


def accumulate_microbatches(
    microbatches: Sequence[tuple[Tensor, Tensor]],
    shard_weights: Sequence[Tensor],
    *,
    ignore_index: int = -100,
    label_smoothing: float = 0.0,
    z_loss_weight: float = 0.0,
    backward: bool = True,
) -> float:
    """Run microbatches with one global valid-token normalization."""
    total_valid = sum(count_valid_targets(targets, ignore_index) for _hidden, targets in microbatches)
    if total_valid == 0:
        zero_loss = vocab_parallel_loss(
            microbatches[0][0],
            shard_weights,
            microbatches[0][1],
            ignore_index=ignore_index,
            label_smoothing=label_smoothing,
            z_loss_weight=z_loss_weight,
            reduction="mean",
        )
        if backward:
            zero_loss.backward()
        return 0.0

    total_loss_value = 0.0
    for hidden_states, targets in microbatches:
        loss = vocab_parallel_loss(
            hidden_states,
            shard_weights,
            targets,
            ignore_index=ignore_index,
            label_smoothing=label_smoothing,
            z_loss_weight=z_loss_weight,
            reduction="sum",
        )
        scaled_loss = loss / float(total_valid)
        if backward:
            scaled_loss.backward()
        total_loss_value += float(scaled_loss.detach().item())
    return total_loss_value
