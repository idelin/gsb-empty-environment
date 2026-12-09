"""Cross-shard selective state-space scan for CPU PyTorch training.

The public high-level entry point is :func:`cross_shard_scan`.  It accepts the
usual SelectiveSSM tensors (``x, delta, A/A_log, B, C`` and optional gate and
skip parameter ``D``), while :func:`cross_shard_state_scan` accepts already
discretized ``decay`` and ``drive`` tensors for custom state transitions.

Time is always represented by a leading axis after the internal normalization.
The high-level helper uses ``time_dim=0`` for ``(T, ...)`` tensors and
``time_dim=1`` for common ``(B, T, ...)`` tensors.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from typing import NamedTuple, Sequence

import torch
import torch.nn as nn
import torch.nn.functional as F

__version__ = "1.0.0"

__all__ = [
    "ShardPlan",
    "ScanResult",
    "build_shard_plan",
    "coerce_reset_steps",
    "cross_shard_scan",
    "cross_shard_selective_scan",
    "cross_shard_state_scan",
    "cross_shard_ssm_scan",
    "scan_cross_shard_ssm",
    "shard_state_scan",
    "scan_shard",
    "serial_state_scan",
    "serial_selective_scan",
    "CrossShardSelectiveSSM",
    "CrossShardSSM",
    "CrossShardScanner",
    "MicroBatchGradientAccumulator",
    "accumulate_microbatches",
]


class ScanResult(NamedTuple):
    """Differentiable scan result.

    The first two fields make ``outputs, final_state = scan(...)`` work.
    """

    outputs: torch.Tensor
    final_state: torch.Tensor
    boundary_states: tuple[torch.Tensor, ...]
    plan: "ShardPlan"

    @property
    def shard_states(self) -> torch.Tensor:
        """Stacked end state of every shard, shape ``(num_shards, *state)``."""
        return torch.stack(self.boundary_states, dim=0)


@dataclass(frozen=True)
class ShardPlan:
    """Contiguous time shards and explicit HiddenReset positions."""

    bounds: tuple[tuple[int, int], ...]
    reset_steps: tuple[int, ...] = ()
    sample_lengths: tuple[int, ...] | None = None

    def __post_init__(self) -> None:
        if not self.bounds:
            raise ValueError("a shard plan must contain at least one shard")

        expected_start = 0
        for start, end in self.bounds:
            if not isinstance(start, int) or not isinstance(end, int):
                raise TypeError("shard bounds must be integer pairs")
            if start < 0 or end < start:
                raise ValueError(f"invalid shard bounds: {(start, end)!r}")
            if start != expected_start:
                raise ValueError(
                    "shard bounds must be contiguous and cover the complete "
                    f"time axis; expected start {expected_start}, got {start}"
                )
            expected_start = end

        total = self.bounds[-1][1]
        for reset in self.reset_steps:
            if reset < 0 or reset >= total:
                raise ValueError(f"reset step {reset} is outside [0, {total})")

    @property
    def total_steps(self) -> int:
        return self.bounds[-1][1]

    @property
    def num_shards(self) -> int:
        return len(self.bounds)

    def reset_mask(
        self,
        *,
        device: torch.device | str | None = None,
        dtype: torch.dtype = torch.bool,
    ) -> torch.Tensor:
        mask = torch.zeros(self.total_steps, dtype=dtype, device=device)
        for step in self.reset_steps:
            mask[step] = True
        return mask


def build_shard_plan(
    total_steps: int,
    *,
    num_shards: int | None = None,
    shard_lengths: Sequence[int] | None = None,
    shard_sizes: Sequence[int] | None = None,
    cuts: Sequence[int] | None = None,
    shard_bounds: Sequence[tuple[int, int]] | None = None,
    sample_lengths: Sequence[int] | None = None,
    sample_boundaries: Sequence[int] | None = None,
    reset_positions: Sequence[int] | None = None,
) -> ShardPlan:
    """Build and validate an uneven shard/reset plan.

    ``sample_lengths`` are packed sample lengths; reset is inserted at every
    cumulative sample start.  ``sample_boundaries`` and ``reset_positions`` are
    zero-based time indices at which the state is cleared before that step.
    """

    total = int(total_steps)
    if total < 0:
        raise ValueError("total_steps must be non-negative")

    if shard_bounds is not None:
        bounds = tuple((int(start), int(end)) for start, end in shard_bounds)
    else:
        lengths = shard_lengths if shard_lengths is not None else shard_sizes
        if lengths is not None:
            values = [int(length) for length in lengths]
            if any(length < 0 for length in values):
                raise ValueError("shard lengths must be non-negative")
            if sum(values) != total:
                raise ValueError(
                    f"shard lengths sum to {sum(values)}, expected {total}"
                )
            bounds = []
            cursor = 0
            for length in values:
                bounds.append((cursor, cursor + length))
                cursor += length
        elif cuts is not None:
            internal = sorted({int(cut) for cut in cuts if 0 < int(cut) < total})
            edges = [0, *internal, total]
            bounds = tuple(zip(edges[:-1], edges[1:]))
        elif num_shards is not None:
            count = int(num_shards)
            if count < 1:
                raise ValueError("num_shards must be at least one")
            base, remainder = divmod(total, count)
            lengths = [base + (1 if index < remainder else 0) for index in range(count)]
            bounds = []
            cursor = 0
            for length in lengths:
                bounds.append((cursor, cursor + length))
                cursor += length
        else:
            bounds = ((0, total),)

    reset_set: set[int] = set()
    sample_tuple = None
    if sample_lengths is not None:
        sample_tuple = tuple(int(length) for length in sample_lengths)
        cursor = 0
        for length in sample_tuple:
            if length < 0:
                raise ValueError("sample lengths must be non-negative")
            if cursor < total:
                reset_set.add(cursor)
            cursor += length
        if cursor != total:
            raise ValueError(
                f"sample lengths sum to {cursor}, but time axis has {total} steps"
            )

    for values in (reset_positions, sample_boundaries):
        if values is None:
            continue
        for value in values:
            step = int(value)
            if 0 <= step < total:
                reset_set.add(step)

    return ShardPlan(
        bounds=bounds,
        reset_steps=tuple(sorted(reset_set)),
        sample_lengths=sample_tuple,
    )


def coerce_reset_steps(reset: object, total_steps: int) -> tuple[int, ...]:
    """Normalize a boolean mask or integer sequence of reset positions."""
    if reset is None:
        return ()

    if isinstance(reset, torch.Tensor):
        if reset.dtype == torch.bool:
            indices = torch.nonzero(reset.reshape(-1), as_tuple=False).flatten().tolist()
        else:
            indices = [int(value) for value in reset.detach().reshape(-1).tolist()]
    else:
        indices = [int(value) for value in reset]

    total = int(total_steps)
    return tuple(sorted({step for step in indices if 0 <= step < total}))


def _move_time_to_front(
    tensor: torch.Tensor, time_dim: int
) -> tuple[torch.Tensor, object]:
    time_dim = int(time_dim)
    if time_dim < 0:
        time_dim += tensor.ndim
    if time_dim == 0:
        return tensor, lambda value: value

    permutation = [time_dim] + [
        index for index in range(tensor.ndim) if index != time_dim
    ]
    moved = tensor.permute(permutation)
    inverse = [0] * tensor.ndim
    for new_index, old_index in enumerate(permutation):
        inverse[old_index] = new_index
    return moved, lambda value: value.permute(inverse)


def _move_optional_time(
    tensor: torch.Tensor | None, time_dim: int
) -> torch.Tensor | None:
    if tensor is None:
        return None
    moved, _ = _move_time_to_front(tensor, time_dim)
    return moved


def _restore_time_to_position(tensor: torch.Tensor, time_dim: int) -> torch.Tensor:
    """Move the leading time axis back to ``time_dim`` in an output tensor."""
    target = int(time_dim)
    if target < 0:
        target += tensor.ndim
    target = max(0, min(target, tensor.ndim - 1))
    if target == 0:
        return tensor

    permutation = list(range(1, tensor.ndim))
    permutation.insert(target, 0)
    return tensor.permute(permutation)


def _apply_precision(tensor: torch.Tensor, precision: str) -> torch.Tensor:
    if precision is None or precision == "auto":
        return tensor
    if precision == "float32":
        return tensor.to(torch.float32)
    if precision == "float64":
        return tensor.to(torch.float64)
    if precision == "float16":
        return tensor.to(torch.float16)
    if precision == "bfloat16":
        return tensor.to(torch.bfloat16)
    if precision == "promote" and tensor.dtype in (
        torch.float16,
        torch.bfloat16,
    ):
        return tensor.float()
    return tensor


def _activate(tensor: torch.Tensor, activation: str | None) -> torch.Tensor:
    if activation is None or activation == "none" or activation == "linear":
        return tensor
    if activation == "softplus":
        return F.softplus(tensor)
    if activation == "silu":
        return F.silu(tensor)
    if activation == "relu":
        return F.relu(tensor)
    if activation == "sigmoid":
        return torch.sigmoid(tensor)
    if activation == "tanh":
        return torch.tanh(tensor)
    raise ValueError(f"unsupported activation: {activation!r}")


def _hillis_prefix_pairs(
    a: torch.Tensor, z: torch.Tensor
) -> tuple[torch.Tensor, torch.Tensor]:
    """Inclusive associative prefix scan for ``h <- a*h + z``.

    The scan is expressed with vectorized shifted compositions.  It has only
    O(log L) Python rounds and no time-axis Python loop.
    """
    coefficient = a
    additive = z
    length = coefficient.shape[0]
    offset = 1

    while offset < length:
        identity_shape = (offset, *coefficient.shape[1:])
        previous_a = torch.cat(
            (coefficient.new_ones(identity_shape), coefficient[:-offset]),
            dim=0,
        )
        previous_z = torch.cat(
            (additive.new_zeros(identity_shape), additive[:-offset]),
            dim=0,
        )
        new_a = coefficient * previous_a
        new_z = coefficient * previous_z + additive
        coefficient = new_a
        additive = new_z
        offset <<= 1

    return coefficient, additive


def _block_prefix_pairs(
    a: torch.Tensor, z: torch.Tensor, block_size: int = 32
) -> tuple[torch.Tensor, torch.Tensor]:
    """Blocked tree prefix pairs with O(L log block_size) vector work."""
    block_size = max(1, int(block_size))
    length = int(a.shape[0])
    if length <= block_size:
        return _hillis_prefix_pairs(a, z)

    padding = (-length) % block_size
    if padding:
        state_shape = a.shape[1:]
        a = torch.cat(
            (a, a.new_ones((padding, *state_shape))),
            dim=0,
        )
        z = torch.cat(
            (z, z.new_zeros((padding, *state_shape))),
            dim=0,
        )

    block_count = a.shape[0] // block_size
    state_ndim = a.ndim - 1
    blocks_a = a.reshape(block_count, block_size, *a.shape[1:])
    blocks_z = z.reshape(block_count, block_size, *z.shape[1:])

    block_permutation = (1, 0) + tuple(range(2, blocks_a.ndim))
    scanned_a, scanned_z = _hillis_prefix_pairs(
        blocks_a.permute(block_permutation),
        blocks_z.permute(block_permutation),
    )
    block_prefix_a = scanned_a.permute(block_permutation)
    block_prefix_z = scanned_z.permute(block_permutation)

    block_end_a = block_prefix_a[:, -1]
    block_end_z = block_prefix_z[:, -1]
    global_a, global_z = _hillis_prefix_pairs(block_end_a, block_end_z)

    start_shape = (1, *block_end_a.shape[1:])
    start_a = torch.cat(
        (block_end_a.new_ones(start_shape), global_a[:-1]), dim=0
    )
    start_z = torch.cat(
        (block_end_z.new_zeros(start_shape), global_z[:-1]), dim=0
    )

    prefix_a = block_prefix_a * start_a.unsqueeze(1)
    prefix_z = block_prefix_a * start_z.unsqueeze(1) + block_prefix_z
    prefix_a = prefix_a.reshape(block_count * block_size, *a.shape[1:])[:length]
    prefix_z = prefix_z.reshape(block_count * block_size, *z.shape[1:])[:length]
    return prefix_a, prefix_z


def _ordered_prefix_states(
    a: torch.Tensor,
    z: torch.Tensor,
    initial: torch.Tensor | None = None,
) -> torch.Tensor:
    state = initial if initial is not None else torch.zeros_like(a[0])
    states = []
    for step in range(a.shape[0]):
        state = a[step] * state + z[step]
        states.append(state)
    return torch.stack(states, dim=0)


def _block_prefix_states(
    a: torch.Tensor,
    z: torch.Tensor,
    initial: torch.Tensor | None = None,
    block_size: int = 32,
) -> torch.Tensor:
    prefix_a, prefix_z = _block_prefix_pairs(a, z, block_size)
    if initial is None:
        initial = torch.zeros_like(prefix_z[0])
    return prefix_a * initial + prefix_z


class _PrefixScanFunction(torch.autograd.Function):
    """Custom first-order scan with linear saved state and exact adjoint.

    Forward uses the blocked associative kernel.  Backward runs the reverse
    adjoint recurrence in vectorized blocked form, so parameter gradients are
    the gradients of the original sequential recurrence rather than of the
    tree grouping used only for the fast forward.
    """

    @staticmethod
    def forward(
        ctx: torch.autograd.function.FunctionCtx,
        a: torch.Tensor,
        z: torch.Tensor,
        initial: torch.Tensor,
        block_size: int,
        algorithm: str,
    ) -> torch.Tensor:
        with torch.no_grad():
            if algorithm == "exact":
                state = _ordered_prefix_states(a, z, initial)
            else:
                state = _block_prefix_states(a, z, initial, block_size)

            previous_state = torch.cat(
                (initial.unsqueeze(0), state[:-1]), dim=0
            )
            ctx.save_for_backward(a, previous_state)
            ctx.block_size = int(block_size)
            ctx.algorithm = algorithm
        return state

    @staticmethod
    def backward(
        ctx: torch.autograd.function.FunctionCtx, grad_state: torch.Tensor
    ) -> tuple[torch.Tensor, torch.Tensor, torch.Tensor, None, None]:
        a, previous_state = ctx.saved_tensors
        with torch.no_grad():
            reversed_gradient = grad_state.flip(0)
            reversed_a = a.flip(0)
            reverse_coefficient = torch.cat(
                (
                    a.new_ones((1, *a.shape[1:])),
                    reversed_a[:-1],
                ),
                dim=0,
            )
            if ctx.algorithm == "exact":
                adjoint_reversed = _ordered_prefix_states(
                    reverse_coefficient, reversed_gradient, None
                )
            else:
                adjoint_reversed = _block_prefix_states(
                    reverse_coefficient,
                    reversed_gradient,
                    None,
                    ctx.block_size,
                )
            adjoint = adjoint_reversed.flip(0)

            grad_a = adjoint * previous_state
            grad_z = adjoint
            grad_initial = adjoint[0] * a[0]
        return grad_a, grad_z, grad_initial, None, None


def _prefix_scan(
    a: torch.Tensor,
    z: torch.Tensor,
    initial: torch.Tensor,
    *,
    block_size: int,
    algorithm: str,
) -> torch.Tensor:
    if algorithm == "eager_exact":
        return _ordered_prefix_states(a, z, initial)
    if algorithm == "eager_tree":
        return _block_prefix_states(a, z, initial, block_size)
    return _PrefixScanFunction.apply(a, z, initial, block_size, algorithm)


def _apply_readout(state: torch.Tensor, readout: torch.Tensor | None) -> torch.Tensor:
    if readout is None:
        return state
    aligned = readout
    extra_dimensions = state.ndim - aligned.ndim
    for _ in range(max(0, extra_dimensions)):
        aligned = aligned.unsqueeze(-2)
    return (state * aligned).sum(dim=-1)


def _scan_time_first(
    decay: torch.Tensor,
    drive: torch.Tensor,
    readout: torch.Tensor | None = None,
    gate: torch.Tensor | None = None,
    skip: torch.Tensor | None = None,
    *,
    plan: ShardPlan | None = None,
    reset_steps: Sequence[int] | None = None,
    initial_state: torch.Tensor | None = None,
    valid_mask: torch.Tensor | None = None,
    block_size: int = 32,
    scan_impl: str = "auto",
    exact_threshold: int = 256,
) -> ScanResult:
    total = int(decay.shape[0])
    if drive.shape[0] != total:
        raise ValueError("decay and drive must have the same leading time length")

    reset_set = set(coerce_reset_steps(reset_steps, total))
    if plan is None:
        plan = build_shard_plan(total)
    elif plan.total_steps != total:
        raise ValueError("shard plan length does not match the time tensor")
    reset_set.update(plan.reset_steps)

    if valid_mask is not None:
        if isinstance(valid_mask, torch.Tensor):
            mask = valid_mask.to(device=decay.device, dtype=torch.bool).reshape(total)
            mask_view = mask.view((total,) + (1,) * (drive.ndim - 1))
            drive = drive * mask_view.to(drive.dtype)
        else:
            mask_tensor = torch.as_tensor(valid_mask, device=decay.device)
            mask = mask_tensor.to(torch.bool).reshape(total)
            mask_view = mask.view((total,) + (1,) * (drive.ndim - 1))
            drive = drive * mask_view.to(drive.dtype)

    carry = (
        initial_state
        if initial_state is not None
        else torch.zeros_like(decay[0])
    )

    with torch.no_grad():
        prototype_state = torch.empty_like(decay[0])
        prototype_output = _apply_readout(
            prototype_state, readout[0] if readout is not None else None
        )
        if skip is not None:
            prototype_output = prototype_output + skip[0]
        if gate is not None:
            prototype_output = prototype_output * gate[0]
        output_step_shape = tuple(prototype_output.shape)
        output_dtype = prototype_output.dtype
        output_device = prototype_output.device

    shard_outputs: list[torch.Tensor] = []
    boundary_states: list[torch.Tensor] = []

    for start, end in plan.bounds:
        if start == end:
            shard_outputs.append(
                torch.empty(
                    (0, *output_step_shape),
                    dtype=output_dtype,
                    device=output_device,
                )
            )
            boundary_states.append(carry)
            continue

        shard_resets = sorted(step for step in reset_set if start <= step < end)
        intervals: list[tuple[int, int, bool]] = []
        interval_start = start
        start_is_reset = start in reset_set

        for reset_step in shard_resets:
            if reset_step > interval_start:
                intervals.append((interval_start, reset_step, start_is_reset))
            interval_start = reset_step
            start_is_reset = True
        intervals.append((interval_start, end, start_is_reset))

        local_outputs: list[torch.Tensor] = []
        for run_start, run_end, run_starts_at_reset in intervals:
            if run_end <= run_start:
                continue

            run_initial = (
                torch.zeros_like(carry) if run_starts_at_reset else carry
            )
            run_length = run_end - run_start
            if scan_impl == "auto":
                algorithm = (
                    "eager_exact"
                    if run_length <= exact_threshold
                    else "block_tree"
                )
            else:
                algorithm = scan_impl
            if algorithm not in {
                "exact",
                "eager_exact",
                "block_tree",
                "eager_tree",
            }:
                raise ValueError(f"unknown scan_impl: {scan_impl!r}")

            state = _prefix_scan(
                decay[run_start:run_end],
                drive[run_start:run_end],
                run_initial,
                block_size=block_size,
                algorithm=algorithm,
            )
            output = _apply_readout(
                state,
                readout[run_start:run_end] if readout is not None else None,
            )
            if skip is not None:
                output = output + skip[run_start:run_end]
            if gate is not None:
                output = output * gate[run_start:run_end]

            local_outputs.append(output)
            carry = state[-1]

        if local_outputs:
            shard_outputs.append(torch.cat(local_outputs, dim=0))
        else:
            shard_outputs.append(
                torch.empty(
                    (0, *output_step_shape),
                    dtype=output_dtype,
                    device=output_device,
                )
            )
        boundary_states.append(carry)

    outputs = torch.cat(shard_outputs, dim=0)
    return ScanResult(
        outputs=outputs,
        final_state=carry,
        boundary_states=tuple(boundary_states),
        plan=plan,
    )


def cross_shard_state_scan(
    decay: torch.Tensor,
    drive: torch.Tensor,
    readout: torch.Tensor | None = None,
    gate: torch.Tensor | None = None,
    skip: torch.Tensor | None = None,
    *,
    time_dim: int = 0,
    plan: ShardPlan | None = None,
    num_shards: int | None = None,
    shard_lengths: Sequence[int] | None = None,
    shard_sizes: Sequence[int] | None = None,
    cuts: Sequence[int] | None = None,
    shard_bounds: Sequence[tuple[int, int]] | None = None,
    sample_lengths: Sequence[int] | None = None,
    sample_boundaries: Sequence[int] | None = None,
    reset: torch.Tensor | Sequence[int] | None = None,
    reset_positions: Sequence[int] | None = None,
    initial_state: torch.Tensor | None = None,
    valid_mask: torch.Tensor | Sequence[bool] | None = None,
    block_size: int = 32,
    scan_impl: str = "auto",
    exact_threshold: int = 256,
    precision: str = "auto",
) -> ScanResult:
    """Scan pre-discretized elementwise transitions ``h = decay*h + drive``.

    ``decay`` and ``drive`` have the same shape with the time axis selected by
    ``time_dim``.  ``readout`` ends in the state channel dimension and is
    broadcast/summed like a selective SSM ``C`` projection.
    """
    total = int(decay.shape[time_dim])
    decay_time, _ = _move_time_to_front(decay, time_dim)
    drive_time, _ = _move_time_to_front(drive, time_dim)
    readout_time = _move_optional_time(readout, time_dim)
    gate_time = _move_optional_time(gate, time_dim)
    skip_time = _move_optional_time(skip, time_dim)

    decay_time = _apply_precision(decay_time, precision)
    drive_time = _apply_precision(drive_time, precision)
    readout_time = _apply_precision(readout_time, precision)
    gate_time = _apply_precision(gate_time, precision)
    skip_time = _apply_precision(skip_time, precision)
    if initial_state is not None:
        initial_state = _apply_precision(initial_state, precision)

    reset_steps = coerce_reset_steps(reset, total)
    reset_steps = tuple(
        sorted(set(reset_steps) | set(coerce_reset_steps(reset_positions, total)))
    )
    if plan is None:
        plan = build_shard_plan(
            total,
            num_shards=num_shards,
            shard_lengths=shard_lengths,
            shard_sizes=shard_sizes,
            cuts=cuts,
            shard_bounds=shard_bounds,
            sample_lengths=sample_lengths,
            sample_boundaries=sample_boundaries,
            reset_positions=reset_steps,
        )

    result = _scan_time_first(
        decay_time,
        drive_time,
        readout_time,
        gate_time,
        skip_time,
        plan=plan,
        initial_state=initial_state,
        valid_mask=valid_mask,
        block_size=block_size,
        scan_impl=scan_impl,
        exact_threshold=exact_threshold,
    )
    outputs = _restore_time_to_position(result.outputs, time_dim)
    return ScanResult(
        outputs=outputs,
        final_state=result.final_state,
        boundary_states=result.boundary_states,
        plan=plan,
    )


def scan_shard(
    decay: torch.Tensor,
    drive: torch.Tensor,
    readout: torch.Tensor | None = None,
    gate: torch.Tensor | None = None,
    skip: torch.Tensor | None = None,
    *,
    initial_state: torch.Tensor | None = None,
    reset_steps: Sequence[int] | None = None,
    block_size: int = 16,
    scan_impl: str = "auto",
    exact_threshold: int = 256,
    precision: str = "auto",
) -> ScanResult:
    """Run one local shard whose tensors already use leading time order."""
    decay = _apply_precision(decay, precision)
    drive = _apply_precision(drive, precision)
    readout = _apply_precision(readout, precision)
    gate = _apply_precision(gate, precision)
    skip = _apply_precision(skip, precision)
    if initial_state is not None:
        initial_state = _apply_precision(initial_state, precision)

    total = int(decay.shape[0])
    plan = ShardPlan(
        bounds=((0, total),),
        reset_steps=tuple(sorted(set(coerce_reset_steps(reset_steps, total)))),
    )
    return _scan_time_first(
        decay,
        drive,
        readout,
        gate,
        skip,
        plan=plan,
        initial_state=initial_state,
        block_size=block_size,
        scan_impl=scan_impl,
        exact_threshold=exact_threshold,
    )


def _prepare_selective_inputs(
    x: torch.Tensor,
    delta: torch.Tensor,
    A: torch.Tensor | None,
    B: torch.Tensor | None,
    C: torch.Tensor | None,
    gate: torch.Tensor | None,
    D: torch.Tensor | None,
    *,
    A_log: torch.Tensor | None,
    dt_bias: torch.Tensor | None,
    delta_activation: str,
    delta_already_discretized: bool,
    gate_activation: str | None,
    time_dim: int,
    precision: str,
) -> dict[str, torch.Tensor | None]:
    if B is None or C is None:
        raise ValueError("SelectiveSSM scan requires B and C")
    if A is None and A_log is None:
        raise ValueError("provide either A (negative transition base) or A_log")

    x_time, _ = _move_time_to_front(x, time_dim)
    delta_time = _move_optional_time(delta, time_dim)
    b_time = _move_optional_time(B, time_dim)
    c_time = _move_optional_time(C, time_dim)
    gate_time = _move_optional_time(gate, time_dim)

    x_time = _apply_precision(x_time, precision)
    delta_time = _apply_precision(delta_time, precision)
    b_time = _apply_precision(b_time, precision)
    c_time = _apply_precision(c_time, precision)
    gate_time = _apply_precision(gate_time, precision)

    if delta_already_discretized:
        dt = delta_time
        if dt_bias is not None:
            dt = dt + dt_bias.to(dtype=dt.dtype, device=dt.device)
    else:
        raw_dt = delta_time
        if dt_bias is not None:
            raw_dt = raw_dt + dt_bias.to(
                dtype=raw_dt.dtype, device=raw_dt.device
            )
        dt = _activate(raw_dt, delta_activation)

    if A_log is not None:
        a_log_value = A_log.to(dtype=dt.dtype, device=dt.device)
        safe_limit = 20.0
        try:
            safe_limit = min(20.0, math.log(torch.finfo(dt.dtype).max))
        except (TypeError, ValueError):
            pass
        a_base = -torch.exp(a_log_value.clamp_max(safe_limit))
    else:
        a_base = A.to(dtype=dt.dtype, device=dt.device)

    if dt.ndim == x_time.ndim:
        dt_state = dt.unsqueeze(-1)
    else:
        dt_state = dt[..., None, None]

    log_decay = torch.clamp(dt_state * a_base, max=0.0)
    decay = torch.exp(log_decay)

    drive = dt_state * b_time.unsqueeze(-2) * x_time.unsqueeze(-1)
    readout = c_time.unsqueeze(-2)

    skip = None
    if D is not None:
        skip = D.to(dtype=x_time.dtype, device=x_time.device) * x_time

    if gate_time is not None and gate_activation is not None:
        gate_time = _activate(gate_time, gate_activation)

    return {
        "decay": decay,
        "drive": drive,
        "readout": readout,
        "gate": gate_time,
        "skip": skip,
    }


def cross_shard_scan(
    x: torch.Tensor,
    delta: torch.Tensor,
    A: torch.Tensor | None = None,
    B: torch.Tensor | None = None,
    C: torch.Tensor | None = None,
    gate: torch.Tensor | None = None,
    D: torch.Tensor | None = None,
    *,
    A_log: torch.Tensor | None = None,
    dt_bias: torch.Tensor | None = None,
    delta_activation: str = "softplus",
    delta_already_discretized: bool = False,
    gate_activation: str | None = None,
    time_dim: int | str = "auto",
    plan: ShardPlan | None = None,
    num_shards: int | None = None,
    shard_lengths: Sequence[int] | None = None,
    shard_sizes: Sequence[int] | None = None,
    cuts: Sequence[int] | None = None,
    shard_bounds: Sequence[tuple[int, int]] | None = None,
    sample_lengths: Sequence[int] | None = None,
    sample_boundaries: Sequence[int] | None = None,
    reset: torch.Tensor | Sequence[int] | None = None,
    reset_positions: Sequence[int] | None = None,
    initial_state: torch.Tensor | None = None,
    valid_mask: torch.Tensor | Sequence[bool] | None = None,
    block_size: int = 16,
    scan_impl: str = "auto",
    exact_threshold: int = 256,
    precision: str = "auto",
) -> ScanResult:
    """Run the cross-shard SelectiveSSM scan with full autograd support.

    Standard Mamba-style equations are used:
    ``decay = exp(softplus(delta + dt_bias) * (-exp(A_log)))``,
    ``drive = dt * B * x``, ``state = decay * state + drive``, and
    ``y = sum(C * state, state channel) + D*x`` followed by an optional gate.
    """
    if time_dim == "auto":
        time_dim = 0 if x.ndim == 2 else 1
    time_dim = int(time_dim)
    total = int(x.shape[time_dim])

    prepared = _prepare_selective_inputs(
        x,
        delta,
        A,
        B,
        C,
        gate,
        D,
        A_log=A_log,
        dt_bias=dt_bias,
        delta_activation=delta_activation,
        delta_already_discretized=delta_already_discretized,
        gate_activation=gate_activation,
        time_dim=time_dim,
        precision=precision,
    )

    reset_steps = coerce_reset_steps(reset, total)
    reset_steps = tuple(
        sorted(set(reset_steps) | set(coerce_reset_steps(reset_positions, total)))
    )
    if plan is None:
        plan = build_shard_plan(
            total,
            num_shards=num_shards,
            shard_lengths=shard_lengths,
            shard_sizes=shard_sizes,
            cuts=cuts,
            shard_bounds=shard_bounds,
            sample_lengths=sample_lengths,
            sample_boundaries=sample_boundaries,
            reset_positions=reset_steps,
        )

    result = _scan_time_first(
        prepared["decay"],
        prepared["drive"],
        prepared["readout"],
        prepared["gate"],
        prepared["skip"],
        plan=plan,
        initial_state=initial_state,
        valid_mask=valid_mask,
        block_size=block_size,
        scan_impl=scan_impl,
        exact_threshold=exact_threshold,
    )
    outputs = _restore_time_to_position(result.outputs, time_dim)
    return ScanResult(
        outputs=outputs,
        final_state=result.final_state,
        boundary_states=result.boundary_states,
        plan=plan,
    )


cross_shard_selective_scan = cross_shard_scan
cross_shard_ssm_scan = cross_shard_scan
scan_cross_shard_ssm = cross_shard_scan
shard_state_scan = cross_shard_state_scan


def serial_state_scan(
    decay: torch.Tensor,
    drive: torch.Tensor,
    readout: torch.Tensor | None = None,
    gate: torch.Tensor | None = None,
    skip: torch.Tensor | None = None,
    *,
    time_dim: int = 0,
    reset: torch.Tensor | Sequence[int] | None = None,
    reset_positions: Sequence[int] | None = None,
    initial_state: torch.Tensor | None = None,
) -> ScanResult:
    """Reference whole-sequence frame-by-frame scan with normal autograd."""
    total = int(decay.shape[time_dim])
    decay_time, _ = _move_time_to_front(decay, time_dim)
    drive_time, _ = _move_time_to_front(drive, time_dim)
    readout_time = _move_optional_time(readout, time_dim)
    gate_time = _move_optional_time(gate, time_dim)
    skip_time = _move_optional_time(skip, time_dim)

    reset_set = set(coerce_reset_steps(reset, total))
    reset_set.update(coerce_reset_steps(reset_positions, total))
    state = initial_state if initial_state is not None else torch.zeros_like(decay_time[0])
    outputs = []
    for step in range(total):
        if step in reset_set:
            state = torch.zeros_like(state)
        state = decay_time[step] * state + drive_time[step]
        output = _apply_readout(
            state, readout_time[step] if readout_time is not None else None
        )
        if skip_time is not None:
            output = output + skip_time[step]
        if gate_time is not None:
            output = output * gate_time[step]
        outputs.append(output)

    stacked = torch.stack(outputs, dim=0)
    outputs_restored = _restore_time_to_position(stacked, time_dim)
    plan = ShardPlan(
        bounds=((0, total),), reset_steps=tuple(sorted(reset_set))
    )
    return ScanResult(outputs_restored, state, (state,), plan)


def serial_selective_scan(
    x: torch.Tensor,
    delta: torch.Tensor,
    A: torch.Tensor | None = None,
    B: torch.Tensor | None = None,
    C: torch.Tensor | None = None,
    gate: torch.Tensor | None = None,
    D: torch.Tensor | None = None,
    *,
    A_log: torch.Tensor | None = None,
    dt_bias: torch.Tensor | None = None,
    delta_activation: str = "softplus",
    delta_already_discretized: bool = False,
    gate_activation: str | None = None,
    time_dim: int | str = "auto",
    reset: torch.Tensor | Sequence[int] | None = None,
    reset_positions: Sequence[int] | None = None,
    sample_lengths: Sequence[int] | None = None,
) -> ScanResult:
    """Single-path sequential SelectiveSSM reference."""
    if time_dim == "auto":
        time_dim = 0 if x.ndim == 2 else 1
    time_dim = int(time_dim)
    total = int(x.shape[time_dim])
    prepared = _prepare_selective_inputs(
        x,
        delta,
        A,
        B,
        C,
        gate,
        D,
        A_log=A_log,
        dt_bias=dt_bias,
        delta_activation=delta_activation,
        delta_already_discretized=delta_already_discretized,
        gate_activation=gate_activation,
        time_dim=time_dim,
        precision="auto",
    )
    reset_steps = coerce_reset_steps(reset, total)
    reset_steps = tuple(
        sorted(set(reset_steps) | set(coerce_reset_steps(reset_positions, total)))
    )
    if sample_lengths is not None:
        plan = build_shard_plan(total, sample_lengths=sample_lengths)
        reset_steps = tuple(sorted(set(reset_steps) | set(plan.reset_steps)))

    result = serial_state_scan(
        prepared["decay"],
        prepared["drive"],
        prepared["readout"],
        prepared["gate"],
        prepared["skip"],
        time_dim=0,
        reset_positions=reset_steps,
    )
    outputs = _restore_time_to_position(result.outputs, time_dim)
    return ScanResult(outputs, result.final_state, result.boundary_states, result.plan)


class CrossShardSelectiveSSM(nn.Module):
    """Convenient parameter container around :func:`cross_shard_scan`."""

    def __init__(
        self,
        d_model: int = 8,
        d_state: int = 16,
        num_shards: int = 4,
        *,
        use_gate_proj: bool = True,
        use_dt_proj: bool = False,
        gate_activation: str = "silu",
        block_size: int = 16,
        scan_impl: str = "auto",
        precision: str = "auto",
        device: torch.device | str | None = None,
        dtype: torch.dtype | None = None,
    ) -> None:
        super().__init__()
        self.d_model = int(d_model)
        self.d_state = int(d_state)
        self.num_shards = int(num_shards)
        self.gate_activation = gate_activation
        self.block_size = block_size
        self.scan_impl = scan_impl
        self.precision = precision

        a_initial = torch.log(
            torch.arange(1, self.d_state + 1, dtype=torch.float32).view(1, -1)
        ).repeat(self.d_model, 1)
        self.A_log = nn.Parameter(a_initial.to(device=device, dtype=dtype))
        self.D = nn.Parameter(torch.ones(self.d_model, device=device, dtype=dtype))
        self.dt_bias = nn.Parameter(
            torch.zeros(self.d_model, device=device, dtype=dtype)
        )
        self.gate_proj = (
            nn.Linear(self.d_model, self.d_model, device=device, dtype=dtype)
            if use_gate_proj
            else None
        )
        self.dt_proj = (
            nn.Linear(self.d_model, self.d_model, device=device, dtype=dtype)
            if use_dt_proj
            else None
        )

    def forward(
        self,
        x: torch.Tensor,
        delta: torch.Tensor | None = None,
        B: torch.Tensor | None = None,
        C: torch.Tensor | None = None,
        gate: torch.Tensor | None = None,
        *,
        shard_lengths: Sequence[int] | None = None,
        num_shards: int | None = None,
        sample_lengths: Sequence[int] | None = None,
        reset: torch.Tensor | Sequence[int] | None = None,
        initial_state: torch.Tensor | None = None,
        return_result: bool = True,
    ) -> ScanResult | tuple[torch.Tensor, torch.Tensor]:
        if B is None or C is None:
            raise ValueError("forward requires B and C projections")
        if delta is None:
            if self.dt_proj is None:
                raise ValueError("delta is required when dt_proj is disabled")
            delta = self.dt_proj(x)

        gate_activation: str | None = None
        if gate is None and self.gate_proj is not None:
            gate = self.gate_proj(x)
            gate_activation = self.gate_activation

        result = cross_shard_scan(
            x,
            delta,
            A_log=self.A_log,
            B=B,
            C=C,
            gate=gate,
            D=self.D,
            dt_bias=self.dt_bias,
            gate_activation=gate_activation,
            time_dim="auto",
            num_shards=num_shards if num_shards is not None else self.num_shards,
            shard_lengths=shard_lengths,
            sample_lengths=sample_lengths,
            reset=reset,
            initial_state=initial_state,
            block_size=self.block_size,
            scan_impl=self.scan_impl,
            precision=self.precision,
        )
        if return_result:
            return result
        return result.outputs, result.final_state


CrossShardSSM = CrossShardSelectiveSSM
CrossShardScanner = CrossShardSelectiveSSM


class MicroBatchGradientAccumulator:
    """Small optimizer-friendly gradient accumulator for micro-batches."""

    def __init__(
        self,
        parameters: Sequence[nn.Parameter] | None = None,
        optimizer: torch.optim.Optimizer | None = None,
        accumulation_steps: int = 1,
    ) -> None:
        self.parameters = list(parameters) if parameters is not None else []
        self.optimizer = optimizer
        self.accumulation_steps = max(1, int(accumulation_steps))
        self.microbatch_count = 0

    def zero_grad(self, set_to_none: bool = True) -> None:
        if self.optimizer is not None:
            self.optimizer.zero_grad(set_to_none=set_to_none)
            return
        for parameter in self.parameters:
            if parameter.grad is not None:
                if set_to_none:
                    parameter.grad = None
                else:
                    parameter.grad.zero_()

    def accumulate(self, loss: torch.Tensor) -> torch.Tensor:
        if not torch.is_tensor(loss):
            raise TypeError("loss must be a torch.Tensor")
        scaled_loss = loss / self.accumulation_steps
        scaled_loss.backward()
        self.microbatch_count += 1
        return loss.detach()

    def step(self) -> None:
        if self.optimizer is None:
            raise RuntimeError("step requires an optimizer")
        self.optimizer.step()
        self.zero_grad()
        self.microbatch_count = 0

    def maybe_step(self) -> bool:
        if self.microbatch_count >= self.accumulation_steps:
            self.step()
            return True
        return False


def accumulate_microbatches(
    scan_callable,
    microbatches: Sequence[object],
    *,
    loss_reducer: str = "mean",
    accumulation_steps: int | None = None,
    optimizer: torch.optim.Optimizer | None = None,
) -> tuple[list[ScanResult], torch.Tensor]:
    """Run scans over microbatches and accumulate their backward gradients."""
    count = len(microbatches)
    if count == 0:
        raise ValueError("microbatches must not be empty")
    steps = accumulation_steps or count
    accumulator = MicroBatchGradientAccumulator(
        optimizer=optimizer, accumulation_steps=steps
    )
    if optimizer is not None:
        accumulator.zero_grad()

    results: list[ScanResult] = []
    losses = []
    for microbatch in microbatches:
        result = scan_callable(microbatch)
        results.append(result)
        loss = result.outputs.pow(2).mean() + result.final_state.pow(2).mean()
        losses.append(loss)
        accumulator.accumulate(loss)
        accumulator.maybe_step()

    total_loss = torch.stack(losses).mean() if loss_reducer == "mean" else torch.stack(losses).sum()
    return results, total_loss
