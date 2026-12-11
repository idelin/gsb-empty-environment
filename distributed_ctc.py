"""Shard-safe, CPU-only CTC loss implemented with PyTorch tensors.

The implementation is intentionally self-contained: it only imports PyTorch
and the Python standard library.  Every shard/rank runs a batched log-domain
CTC forward/backward kernel.  Emission matrices are never concatenated or
all-gathered; only per-sample scalar losses and fixed-size counts are reduced.

The public entry points are:

* :func:`ctc_loss` -- single-machine vectorized CTC loss.
* :func:`ctc_loss_per_sample` -- per-sample losses with invalid samples zeroed.
* :func:`ctc_loss_shards` -- aggregate already split sample shards in one process.
* :func:`sharded_ctc_loss` -- split one batch by explicit shard sizes and reduce.
* :class:`DistributedCTCLoss` -- use with ``torch.distributed`` (CPU/Gloo).
* :func:`distributed_ctc_loss` -- dispatch to distributed or sharded execution.
"""

from __future__ import annotations

from dataclasses import dataclass
from collections.abc import Sequence
from typing import Any, Optional, Union

import torch
from torch import Tensor
import torch.nn as nn

try:
    import torch.distributed as dist
except Exception:  # pragma: no cover - environments without distributed support
    dist = None  # type: ignore[assignment]


__all__ = [
    "CTCDistributedLoss",
    "DistributedCTCLoss",
    "DistributedCTC",
    "ParallelCTCLoss",
    "RobustCTCLoss",
    "ctc_loss",
    "ctc_loss_per_sample",
    "ctc_loss_per_sample_with_mask",
    "ctc_loss_shards",
    "sharded_ctc_loss",
    "split_ctc_batch",
    "distributed_ctc_loss",
    "ctc_distributed_loss",
    "parallel_ctc_loss",
    "robust_ctc_loss",
    "init_cpu_process_group",
]


_NEG_INF = float("-inf")
_Lengths = Union[Tensor, Sequence[int]]
_Shard = tuple[Tensor, Tensor, _Lengths, _Lengths]
_Reduction = str


@dataclass(frozen=True)
class _CTCSpec:
    """All per-batch CTC graph metadata.  Tensors are on the emission device."""

    expanded_targets: Tensor
    state_lengths: Tensor
    state_valid: Tensor
    skip_allowed: Tensor
    accept_mask: Tensor
    input_lengths: Tensor
    blank: int
    mask_invalid: bool


def _as_long_tensor(value: _Lengths, device: torch.device, name: str) -> Tensor:
    tensor = torch.as_tensor(value, device=device, dtype=torch.long)
    if tensor.ndim == 0:
        tensor = tensor.reshape(1)
    if tensor.ndim != 1:
        raise ValueError(f"{name} must be a one-dimensional integer tensor/sequence")
    if torch.any(tensor < 0):
        raise ValueError(f"{name} must contain non-negative lengths")
    return tensor


def _layout_log_probs(log_probs: Tensor, batch_first: bool) -> Tensor:
    if not isinstance(log_probs, Tensor):
        raise TypeError("log_probs must be a torch.Tensor")
    if log_probs.ndim != 3:
        raise ValueError(
            "log_probs must have shape (T, B, C), or (B, T, C) when batch_first=True"
        )
    if batch_first:
        return log_probs.transpose(0, 1)
    return log_probs


def _build_ctc_spec(
    targets: Union[Tensor, Sequence[int]],
    target_lengths: _Lengths,
    input_lengths: _Lengths,
    blank: int,
    device: torch.device,
    mask_invalid: bool,
) -> _CTCSpec:
    if not isinstance(targets, Tensor):
        targets = torch.as_tensor(targets)
    targets = targets.to(device)

    target_lengths_t = _as_long_tensor(target_lengths, device, "target_lengths")
    input_lengths_t = _as_long_tensor(input_lengths, device, "input_lengths")
    batch_size = target_lengths_t.numel()
    if input_lengths_t.numel() != batch_size:
        raise ValueError("input_lengths and target_lengths must have the same batch size")
    if not isinstance(blank, int) or isinstance(blank, bool) or blank < 0:
        raise ValueError("blank must be a non-negative integer label id")

    max_target_length = int(target_lengths_t.max().item()) if batch_size else 0
    if max_target_length <= 0:
        expanded_width = 1
        expanded = torch.full(
            (batch_size, 1), int(blank), dtype=torch.long, device=device
        )
    elif targets.ndim == 2:
        if targets.shape[0] != batch_size:
            raise ValueError("padded targets.shape[0] must equal target_lengths.numel()")
        if max_target_length > targets.shape[1]:
            raise ValueError("target_lengths exceeds the padded target width")
        expanded_width = 2 * max_target_length + 1
        expanded = torch.full(
            (batch_size, expanded_width),
            int(blank),
            dtype=torch.long,
            device=device,
        )
        odd_positions = torch.arange(
            max_target_length, device=device, dtype=torch.long
        ) * 2 + 1
        expanded[:, odd_positions] = targets[:, :max_target_length]
    elif targets.ndim == 1:
        expected_targets = int(target_lengths_t.sum().item())
        if targets.numel() != expected_targets:
            raise ValueError(
                "For 1D concatenated targets, targets.numel() must equal sum(target_lengths)"
            )
        expanded_width = 2 * max_target_length + 1
        expanded = torch.full(
            (batch_size, expanded_width),
            int(blank),
            dtype=torch.long,
            device=device,
        )
        if max_target_length > 0 and batch_size > 0:
            starts = torch.zeros(batch_size, dtype=torch.long, device=device)
            if batch_size > 1:
                starts[1:] = torch.cumsum(target_lengths_t[:-1], dim=0)
            columns = torch.arange(
                max_target_length, device=device, dtype=torch.long
            ).view(1, max_target_length)
            column_valid = columns < target_lengths_t.view(batch_size, 1)
            rows = torch.arange(batch_size, device=device, dtype=torch.long).view(
                batch_size, 1
            ).expand(batch_size, max_target_length)
            odd_positions = columns * 2 + 1
            flat_indices = starts.view(batch_size, 1) + columns
            valid_rows = rows[column_valid]
            valid_odd = odd_positions[column_valid]
            valid_flat = flat_indices[column_valid]
            expanded[valid_rows, valid_odd] = targets[valid_flat]
    else:
        raise ValueError(
            "targets must be a 1D concatenated tensor or a 2D padded (B, S) tensor"
        )

    state_lengths = 2 * target_lengths_t + 1
    state_positions = torch.arange(expanded_width, device=device, dtype=torch.long).view(
        1, expanded_width
    )
    state_valid = state_positions < state_lengths.view(batch_size, 1)

    expanded = expanded.masked_fill(~state_valid, int(blank))

    skip_allowed = torch.zeros(
        (batch_size, expanded_width), dtype=torch.bool, device=device
    )
    if expanded_width >= 3:
        skip_allowed[:, 2:] = expanded[:, 2:] != expanded[:, :-2]

    accept_mask = torch.zeros(
        (batch_size, expanded_width), dtype=torch.bool, device=device
    )
    if batch_size > 0:
        batch_rows = torch.arange(batch_size, device=device, dtype=torch.long)
        accept_mask[batch_rows, state_lengths - 1] = True
        nonempty = target_lengths_t > 0
        if torch.any(nonempty):
            accept_mask[
                batch_rows[nonempty], state_lengths[nonempty] - 2
            ] = True

    return _CTCSpec(
        expanded_targets=expanded,
        state_lengths=state_lengths,
        state_valid=state_valid,
        skip_allowed=skip_allowed,
        accept_mask=accept_mask,
        input_lengths=input_lengths_t,
        blank=int(blank),
        mask_invalid=bool(mask_invalid),
    )


def _ctc_forward_kernel(
    log_probs: Tensor, spec: _CTCSpec
) -> tuple[Tensor, Tensor, Tensor, Tensor, Tensor]:
    """Return loss, valid mask, log-likelihood, alpha table and compute lp."""
    original_dtype = log_probs.dtype
    compute_dtype = (
        torch.float64
        if log_probs.dtype in (torch.float16, torch.bfloat16, torch.float32)
        else log_probs.dtype
    )
    lp = log_probs.detach().to(compute_dtype)
    if lp.ndim != 3:
        raise ValueError("internal log_probs must be 3D")

    time_size, batch_size, class_count = lp.shape
    state_count = spec.expanded_targets.shape[1]
    device = lp.device
    if torch.any(spec.input_lengths > time_size):
        raise ValueError("input_lengths must not exceed the time dimension of log_probs")
    neg_inf = torch.full((), _NEG_INF, dtype=compute_dtype, device=device)
    alpha = torch.empty(
        (time_size, batch_size, state_count), dtype=compute_dtype, device=device
    )

    if time_size == 0:
        valid = spec.input_lengths == 0
        ll = torch.zeros(batch_size, dtype=compute_dtype, device=device)
        ll = torch.where(valid, ll, torch.full_like(ll, _NEG_INF))
        raw_loss = -ll
        if spec.mask_invalid:
            losses = torch.where(
                valid, raw_loss, torch.zeros_like(raw_loss)
            ).to(original_dtype)
        else:
            losses = raw_loss.to(original_dtype)
        return losses, valid, ll, alpha, lp

    previous = torch.full(
        (batch_size, state_count), _NEG_INF, dtype=compute_dtype, device=device
    )

    first_emission = torch.gather(lp[0], 1, spec.expanded_targets)
    current = torch.full_like(previous, _NEG_INF)
    current[:, 0] = first_emission[:, 0]
    if state_count > 1:
        first_label_emission = first_emission[:, 1]
        current[:, 1] = torch.where(
            spec.state_valid[:, 1],
            first_label_emission,
            torch.full((batch_size,), _NEG_INF, dtype=compute_dtype, device=device),
        )
    first_frame_active = (spec.input_lengths > 0).unsqueeze(1)
    current = torch.where(first_frame_active, current, previous)
    alpha[0] = current
    previous = current

    for time_index in range(1, time_size):
        emission = torch.gather(lp[time_index], 1, spec.expanded_targets)

        predecessor_same = previous
        predecessor_one = torch.full_like(previous, _NEG_INF)
        if state_count > 1:
            predecessor_one[:, 1:] = previous[:, :-1]

        predecessor_two = torch.full_like(previous, _NEG_INF)
        if state_count >= 3:
            two_step_values = previous[:, :-2]
            predecessor_two[:, 2:] = torch.where(
                spec.skip_allowed[:, 2:],
                two_step_values,
                torch.full_like(two_step_values, _NEG_INF),
            )

        transition_log = torch.logsumexp(
            torch.stack(
                (predecessor_same, predecessor_one, predecessor_two), dim=-1
            ),
            dim=-1,
        )
        current = emission + transition_log
        current = torch.where(
            spec.state_valid, current, torch.full_like(current, _NEG_INF)
        )

        frame_active = (spec.input_lengths > time_index).unsqueeze(1)
        current = torch.where(frame_active, current, previous)
        alpha[time_index] = current
        previous = current

    batch_rows = torch.arange(batch_size, device=device, dtype=torch.long)
    last_time = torch.clamp(spec.input_lengths, min=1).to(torch.long) - 1
    last_alpha = alpha[last_time, batch_rows]
    final_candidates = torch.where(
        spec.accept_mask, last_alpha, torch.full_like(last_alpha, _NEG_INF)
    )
    log_likelihood = torch.logsumexp(final_candidates, dim=1)
    valid = torch.isfinite(log_likelihood) & (spec.input_lengths > 0)

    raw_loss = -log_likelihood
    if spec.mask_invalid:
        losses = torch.where(
            valid, raw_loss, torch.zeros_like(raw_loss)
        ).to(original_dtype)
    else:
        losses = raw_loss.to(original_dtype)
    return losses, valid, log_likelihood, alpha, lp


class _VectorizedCTCFn(torch.autograd.Function):
    @staticmethod
    def forward(ctx, log_probs: Tensor, spec: _CTCSpec) -> tuple[Tensor, Tensor]:
        losses, valid, log_likelihood, alpha, compute_log_probs = _ctc_forward_kernel(
            log_probs, spec
        )
        ctx.save_for_backward(
            compute_log_probs,
            spec.expanded_targets,
            spec.state_valid,
            spec.skip_allowed,
            spec.accept_mask,
            spec.input_lengths,
            alpha,
            log_likelihood,
            valid,
        )
        ctx.output_dtype = log_probs.dtype
        ctx.mask_invalid = spec.mask_invalid
        return losses, valid

    @staticmethod
    def backward(
        ctx, grad_loss: Tensor, grad_valid: Optional[Tensor] = None
    ) -> tuple[Optional[Tensor], None]:
        (
            saved_log_probs,
            expanded_targets,
            state_valid,
            skip_allowed,
            accept_mask,
            input_lengths,
            alpha,
            log_likelihood,
            valid,
        ) = ctx.saved_tensors

        grad_loss_compute = grad_loss.detach().to(torch.float64)
        time_size, batch_size, class_count = saved_log_probs.shape
        grad_log_probs = torch.zeros_like(saved_log_probs)

        if time_size == 0 or batch_size == 0:
            return grad_log_probs.to(ctx.output_dtype), None

        state_count = expanded_targets.shape[1]
        device = saved_log_probs.device
        accept_beta = torch.full(
            (batch_size, state_count), _NEG_INF, dtype=torch.float64, device=device
        )
        accept_beta[accept_mask] = 0.0
        beta_after = accept_beta.clone()

        for time_index in range(time_size - 1, -1, -1):
            last_frame_here = input_lengths == (time_index + 1)
            if torch.any(last_frame_here):
                beta_after = torch.where(
                    last_frame_here.unsqueeze(1), accept_beta, beta_after
                )

            active_sample = (time_index < input_lengths) & valid
            occupancy_log = alpha[time_index] + beta_after - log_likelihood.unsqueeze(1)
            occupancy_mask = active_sample.unsqueeze(1) & state_valid
            safe_occupancy_log = torch.where(
                occupancy_mask, occupancy_log, torch.zeros_like(occupancy_log)
            )
            occupancy = torch.exp(safe_occupancy_log)
            occupancy = torch.where(occupancy_mask, occupancy, torch.zeros_like(occupancy))

            gradient_by_symbol = torch.zeros(
                (batch_size, class_count), dtype=torch.float64, device=device
            )
            gradient_by_symbol.scatter_add_(1, expanded_targets, occupancy)

            sample_scale = grad_loss_compute * active_sample.to(torch.float64)
            grad_log_probs[time_index] = (
                -gradient_by_symbol * sample_scale.unsqueeze(1)
            )

            if time_index > 0:
                emission_next = torch.gather(
                    saved_log_probs[time_index], 1, expanded_targets
                )
                same_successor = emission_next + beta_after

                one_successor = torch.full_like(beta_after, _NEG_INF)
                if state_count > 1:
                    one_successor[:, :-1] = (
                        emission_next[:, 1:] + beta_after[:, 1:]
                    )

                two_successor = torch.full_like(beta_after, _NEG_INF)
                if state_count >= 3:
                    two_values = emission_next[:, 2:] + beta_after[:, 2:]
                    two_successor[:, :-2] = torch.where(
                        skip_allowed[:, 2:],
                        two_values,
                        torch.full_like(two_values, _NEG_INF),
                    )

                beta_previous = torch.logsumexp(
                    torch.stack(
                        (same_successor, one_successor, two_successor), dim=-1
                    ),
                    dim=-1,
                )
                beta_after = torch.where(
                    state_valid,
                    beta_previous,
                    torch.full_like(beta_previous, _NEG_INF),
                )

        return grad_log_probs.to(ctx.output_dtype), None


def ctc_loss_per_sample_with_mask(
    log_probs: Tensor,
    targets: Union[Tensor, Sequence[int]],
    input_lengths: _Lengths,
    target_lengths: _Lengths,
    *,
    blank: int = 0,
    batch_first: bool = False,
    zero_infinity: bool = True,
) -> tuple[Tensor, Tensor]:
    """Return ``(loss_per_sample, valid_mask)``; invalid losses are zero."""
    lp = _layout_log_probs(log_probs, batch_first)
    if not (0 <= int(blank) < lp.shape[-1]):
        raise ValueError(f"blank={blank} is outside the class dimension C={lp.shape[-1]}")
    spec = _build_ctc_spec(
        targets,
        target_lengths,
        input_lengths,
        blank,
        lp.device,
        mask_invalid=zero_infinity,
    )
    if (
        int(spec.expanded_targets.min().item()) < 0
        or int(spec.expanded_targets.max().item()) >= lp.shape[-1]
    ):
        raise ValueError("targets contain a label id outside the emission class dimension")
    return _VectorizedCTCFn.apply(lp, spec)


def ctc_loss_per_sample(
    log_probs: Tensor,
    targets: Union[Tensor, Sequence[int]],
    input_lengths: _Lengths,
    target_lengths: _Lengths,
    *,
    blank: int = 0,
    batch_first: bool = False,
    zero_infinity: bool = True,
) -> Tensor:
    """Return per-sample CTC losses with impossible samples masked to zero."""
    losses, _valid = ctc_loss_per_sample_with_mask(
        log_probs,
        targets,
        input_lengths,
        target_lengths,
        blank=blank,
        batch_first=batch_first,
        zero_infinity=zero_infinity,
    )
    return losses


def ctc_loss(
    log_probs: Tensor,
    targets: Union[Tensor, Sequence[int]],
    input_lengths: _Lengths,
    target_lengths: _Lengths,
    *,
    blank: int = 0,
    reduction: _Reduction = "mean",
    batch_first: bool = False,
    zero_infinity: bool = True,
) -> Tensor:
    """Vectorized robust CTC loss for one local batch.

    ``reduction="mean"`` divides by the number of local samples, including
    samples whose impossible CTC alignment was masked to zero.  This matches
    ``F.ctc_loss(..., reduction="mean", zero_infinity=True)``.
    """
    if reduction not in ("none", "mean", "sum"):
        raise ValueError("reduction must be one of 'none', 'mean', or 'sum'")
    losses = ctc_loss_per_sample(
        log_probs,
        targets,
        input_lengths,
        target_lengths,
        blank=blank,
        batch_first=batch_first,
        zero_infinity=zero_infinity,
    )
    if reduction == "none":
        return losses
    total = losses.sum()
    if reduction == "sum":
        return total
    return total / losses.numel()


def _aggregate_shard_losses(
    losses_parts: Sequence[Tensor],
    valid_parts: Sequence[Tensor],
    batch_sizes: Sequence[int],
    *,
    reduction: _Reduction,
    normalize_over_valid: bool,
) -> Tensor:
    losses = torch.cat(list(losses_parts), dim=0)
    if reduction == "none":
        return losses
    total = losses.sum()
    if reduction == "sum":
        return total
    if normalize_over_valid:
        denominator = sum(int(valid.sum().item()) for valid in valid_parts)
    else:
        denominator = sum(int(batch_size) for batch_size in batch_sizes)
    denominator = max(denominator, 1)
    return total / denominator


def ctc_loss_shards(
    log_probs_shards: Sequence[Tensor],
    targets_shards: Sequence[Union[Tensor, Sequence[int]]],
    input_lengths_shards: Sequence[_Lengths],
    target_lengths_shards: Sequence[_Lengths],
    *,
    blank: int = 0,
    reduction: _Reduction = "mean",
    batch_first: bool = False,
    zero_infinity: bool = True,
    normalize_over_valid: bool = False,
) -> Tensor:
    """Compute CTC independently on sample shards and reduce only scalar losses.

    The shard loop is over replicas/shards, not over utterances.  Each shard
    uses the batched vectorized CTC kernel.  Passing tensor shards that are
    views of one full emission tensor preserves autograd through slice views;
    no full emission matrix is materialized by this function.
    """
    shard_count = len(log_probs_shards)
    if not (
        len(targets_shards) == shard_count
        and len(input_lengths_shards) == shard_count
        and len(target_lengths_shards) == shard_count
    ):
        raise ValueError("all shard argument sequences must have the same length")
    if reduction not in ("none", "mean", "sum"):
        raise ValueError("reduction must be one of 'none', 'mean', or 'sum'")

    losses_parts: list[Tensor] = []
    valid_parts: list[Tensor] = []
    batch_sizes: list[int] = []
    batch_dimension = 0 if batch_first else 1

    for log_probs_shard, targets_shard, input_lengths, target_lengths in zip(
        log_probs_shards,
        targets_shards,
        input_lengths_shards,
        target_lengths_shards,
    ):
        losses, valid = ctc_loss_per_sample_with_mask(
            log_probs_shard,
            targets_shard,
            input_lengths,
            target_lengths,
            blank=blank,
            batch_first=batch_first,
            zero_infinity=zero_infinity,
        )
        losses_parts.append(losses)
        valid_parts.append(valid)
        batch_sizes.append(int(log_probs_shard.shape[batch_dimension]))

    return _aggregate_shard_losses(
        losses_parts,
        valid_parts,
        batch_sizes,
        reduction=reduction,
        normalize_over_valid=normalize_over_valid,
    )


def split_ctc_batch(
    log_probs: Tensor,
    targets: Union[Tensor, Sequence[int]],
    input_lengths: _Lengths,
    target_lengths: _Lengths,
    shard_sizes: Sequence[int],
    *,
    batch_first: bool = False,
) -> list[_Shard]:
    """Split a full CTC batch into sample shards without copying emissions.

    ``shard_sizes`` is along the batch dimension and may contain zeros for
    empty shards.  For concatenated 1D targets, target segments are split using
    ``target_lengths``.
    """
    if not isinstance(log_probs, Tensor):
        raise TypeError("log_probs must be a torch.Tensor")
    sizes = [int(size) for size in shard_sizes]
    batch_dimension = 0 if batch_first else 1
    batch_size = int(log_probs.shape[batch_dimension])
    if sum(sizes) != batch_size:
        raise ValueError(f"shard_sizes sum {sum(sizes)} != batch size {batch_size}")
    if any(size < 0 for size in sizes):
        raise ValueError("shard_sizes must be non-negative")

    input_lengths_t = _as_long_tensor(input_lengths, log_probs.device, "input_lengths")
    target_lengths_t = _as_long_tensor(target_lengths, log_probs.device, "target_lengths")
    if input_lengths_t.numel() != batch_size or target_lengths_t.numel() != batch_size:
        raise ValueError("length tensors must have one entry per batch sample")

    log_probs_parts = torch.split(log_probs, sizes, dim=batch_dimension)
    input_lengths_parts = torch.split(input_lengths_t, sizes, dim=0)
    target_lengths_parts = torch.split(target_lengths_t, sizes, dim=0)

    if isinstance(targets, Tensor) and targets.ndim == 2:
        targets_parts = list(torch.split(targets, sizes, dim=0))
    else:
        targets_t = targets if isinstance(targets, Tensor) else torch.as_tensor(targets)
        target_offsets = torch.zeros(
            batch_size + 1, dtype=torch.long, device=target_lengths_t.device
        )
        target_offsets[1:] = torch.cumsum(target_lengths_t, dim=0)
        targets_parts: list[Tensor] = []
        sample_start = 0
        target_start = 0
        for size in sizes:
            sample_end = sample_start + size
            target_end = int(target_offsets[sample_end].item())
            targets_parts.append(targets_t[target_start:target_end])
            sample_start = sample_end
            target_start = target_end

    return list(
        zip(
            log_probs_parts,
            targets_parts,
            input_lengths_parts,
            target_lengths_parts,
        )
    )


def sharded_ctc_loss(
    log_probs: Tensor,
    targets: Union[Tensor, Sequence[int]],
    input_lengths: _Lengths,
    target_lengths: _Lengths,
    shard_sizes: Sequence[int],
    *,
    blank: int = 0,
    reduction: _Reduction = "mean",
    batch_first: bool = False,
    zero_infinity: bool = True,
    normalize_over_valid: bool = False,
) -> Tensor:
    """Split one batch into ``shard_sizes`` and run :func:`ctc_loss_shards`."""
    shards = split_ctc_batch(
        log_probs,
        targets,
        input_lengths,
        target_lengths,
        shard_sizes,
        batch_first=batch_first,
    )
    return ctc_loss_shards(
        [shard[0] for shard in shards],
        [shard[1] for shard in shards],
        [shard[2] for shard in shards],
        [shard[3] for shard in shards],
        blank=blank,
        reduction=reduction,
        batch_first=batch_first,
        zero_infinity=zero_infinity,
        normalize_over_valid=normalize_over_valid,
    )


def _distributed_available() -> bool:
    return dist is not None and dist.is_available() and dist.is_initialized()


def _all_reduce_count(local_count: int, group: Optional[Any], device: torch.device) -> int:
    count_tensor = torch.tensor([int(local_count)], dtype=torch.long, device=device)
    if _distributed_available():
        dist.all_reduce(count_tensor, op=dist.ReduceOp.SUM, group=group)
    return int(count_tensor.item())


class _AllReduceSum(torch.autograd.Function):
    @staticmethod
    def forward(ctx, value: Tensor, group: Optional[Any]) -> Tensor:
        reduced = value.detach().clone()
        if _distributed_available():
            dist.all_reduce(reduced, op=dist.ReduceOp.SUM, group=group)
        return reduced

    @staticmethod
    def backward(ctx, grad_output: Tensor) -> tuple[Tensor, None]:
        return grad_output, None


class DistributedCTCLoss(nn.Module):
    """Data-parallel CTC loss with shard-weighted global normalization.

    Each rank supplies only its sample shard.  For ``reduction="mean"`` the
    denominator is the globally reduced sample count (or valid count when
    ``normalize_over_valid=True``), so highly uneven shards are weighted by
    their actual number of samples rather than by rank count.
    """

    def __init__(
        self,
        blank: int = 0,
        reduction: _Reduction = "mean",
        zero_infinity: bool = True,
        normalize_over_valid: bool = False,
        group: Optional[Any] = None,
        batch_first: bool = False,
    ) -> None:
        super().__init__()
        if reduction not in ("none", "mean", "sum"):
            raise ValueError("reduction must be one of 'none', 'mean', or 'sum'")
        self.blank = int(blank)
        self.reduction = reduction
        self.zero_infinity = bool(zero_infinity)
        self.normalize_over_valid = bool(normalize_over_valid)
        self.group = group
        self.batch_first = bool(batch_first)

    def forward(
        self,
        log_probs: Tensor,
        targets: Union[Tensor, Sequence[int]],
        input_lengths: _Lengths,
        target_lengths: _Lengths,
    ) -> Tensor:
        lp = _layout_log_probs(log_probs, self.batch_first)
        if not (0 <= self.blank < lp.shape[-1]):
            raise ValueError(
                f"blank={self.blank} is outside the class dimension C={lp.shape[-1]}"
            )
        spec = _build_ctc_spec(
            targets,
            target_lengths,
            input_lengths,
            self.blank,
            lp.device,
            mask_invalid=self.zero_infinity,
        )
        if (
            int(spec.expanded_targets.min().item()) < 0
            or int(spec.expanded_targets.max().item()) >= lp.shape[-1]
        ):
            raise ValueError("targets contain a label id outside the emission class dimension")

        losses, valid = _VectorizedCTCFn.apply(lp, spec)
        batch_dimension = 0 if self.batch_first else 1
        local_batch_size = int(lp.shape[batch_dimension])

        if self.reduction == "none":
            return losses

        local_sum = losses.sum()
        if self.reduction == "sum":
            return _AllReduceSum.apply(local_sum, self.group)

        if self.normalize_over_valid:
            local_denominator = int(valid.sum().item())
        else:
            local_denominator = local_batch_size

        global_denominator = _all_reduce_count(
            local_denominator, self.group, lp.device
        )
        global_denominator = max(global_denominator, 1)
        local_scaled = local_sum / global_denominator
        return _AllReduceSum.apply(local_scaled, self.group)


CTCDistributedLoss = DistributedCTCLoss
RobustCTCLoss = DistributedCTCLoss
DistributedCTC = DistributedCTCLoss
ParallelCTCLoss = DistributedCTCLoss


def init_cpu_process_group(
    rank: int,
    world_size: int,
    *,
    master_addr: str = "127.0.0.1",
    master_port: Union[int, str] = "29500",
    group: Optional[Any] = None,
) -> Any:
    """Initialize a CPU Gloo process group for multi-replica smoke tests."""
    if dist is None:
        raise RuntimeError("torch.distributed is unavailable in this PyTorch build")
    if dist.is_available() and dist.is_initialized():
        return dist.group.WORLD
    import os

    os.environ.setdefault("MASTER_ADDR", str(master_addr))
    os.environ.setdefault("MASTER_PORT", str(master_port))
    dist.init_process_group(
        backend="gloo", rank=int(rank), world_size=int(world_size), group=group
    )
    return dist.group.WORLD


def distributed_ctc_loss(
    log_probs: Union[Tensor, Sequence[Tensor]],
    targets: Optional[Union[Tensor, Sequence[Any], Sequence[Tensor]]] = None,
    input_lengths: Optional[Union[_Lengths, Sequence[_Lengths]]] = None,
    target_lengths: Optional[Union[_Lengths, Sequence[_Lengths]]] = None,
    *,
    shard_sizes: Optional[Sequence[int]] = None,
    shard_specs: Optional[Sequence[_Shard]] = None,
    blank: int = 0,
    reduction: _Reduction = "mean",
    batch_first: bool = False,
    zero_infinity: bool = True,
    normalize_over_valid: bool = False,
    group: Optional[Any] = None,
) -> Tensor:
    """Unified entry point.

    Execution modes:

    1. ``shard_specs=[(lp, targets, il, tl), ...]``: aggregate explicit shards
       in the current process.
    2. Four parallel sequences of shard arguments: pass sequences as
       ``log_probs``, ``targets``, ``input_lengths`` and ``target_lengths``.
    3. A single tensor plus ``shard_sizes``: split and aggregate locally.
    4. A single tensor under an initialized ``torch.distributed`` group: run
       :class:`DistributedCTCLoss` on the rank-local shard.
    5. Otherwise: run the ordinary single-batch :func:`ctc_loss`.
    """
    common = dict(
        blank=blank,
        reduction=reduction,
        batch_first=batch_first,
        zero_infinity=zero_infinity,
        normalize_over_valid=normalize_over_valid,
    )

    if shard_specs is not None:
        if targets is not None or input_lengths is not None or target_lengths is not None:
            raise ValueError("do not pass both shard_specs and the separate shard arguments")
        return ctc_loss_shards(
            [shard[0] for shard in shard_specs],
            [shard[1] for shard in shard_specs],
            [shard[2] for shard in shard_specs],
            [shard[3] for shard in shard_specs],
            **common,
        )

    if isinstance(log_probs, Sequence) and not isinstance(log_probs, Tensor):
        if targets is None or input_lengths is None or target_lengths is None:
            raise ValueError("parallel shard sequences require all four argument sequences")
        return ctc_loss_shards(
            log_probs,  # type: ignore[arg-type]
            targets,  # type: ignore[arg-type]
            input_lengths,  # type: ignore[arg-type]
            target_lengths,  # type: ignore[arg-type]
            **common,
        )

    if shard_sizes is not None:
        if targets is None or input_lengths is None or target_lengths is None:
            raise ValueError("shard_sizes requires targets and length tensors")
        return sharded_ctc_loss(
            log_probs,
            targets,
            input_lengths,
            target_lengths,
            shard_sizes,
            **common,
        )

    if _distributed_available():
        if targets is None or input_lengths is None or target_lengths is None:
            raise ValueError("distributed mode requires targets and length tensors")
        return DistributedCTCLoss(
            blank=blank,
            reduction=reduction,
            zero_infinity=zero_infinity,
            normalize_over_valid=normalize_over_valid,
            group=group,
            batch_first=batch_first,
        )(log_probs, targets, input_lengths, target_lengths)

    if targets is None or input_lengths is None or target_lengths is None:
        raise ValueError("ctc_loss requires targets and length tensors")
    return ctc_loss(
        log_probs,
        targets,
        input_lengths,
        target_lengths,
        **common,
    )


parallel_ctc_loss = ctc_loss_shards
ctc_distributed_loss = distributed_ctc_loss
robust_ctc_loss = ctc_loss
