"""Deterministic grouped calibration and fake quantization."""

from __future__ import annotations

import math
from typing import Iterable, List, Optional, Sequence, Tuple, Union

import torch

from .rounding import stable_round
from .types import FakeQuantResult, GroupedQParams


def resolve_quant_range(
    *,
    num_bits: int = 8,
    signed: Optional[bool] = None,
    quant_min: Optional[int] = None,
    quant_max: Optional[int] = None,
    dtype: Optional[Union[str, torch.dtype]] = None,
) -> Tuple[int, int, bool]:
    """Resolve a signed/unsigned integer quantization range."""

    if num_bits <= 0:
        raise ValueError("num_bits must be positive")
    if signed is None:
        name = str(dtype).lower() if dtype is not None else "qint8"
        if "quint" in name or "uint" in name or "quint8" in name:
            signed = False
        elif "qint" in name or "int8" in name:
            signed = True
        else:
            signed = True

    if quant_min is None and quant_max is None:
        if signed:
            quant_min = -(2 ** (num_bits - 1))
            quant_max = 2 ** (num_bits - 1) - 1
        else:
            quant_min = 0
            quant_max = 2**num_bits - 1
    elif quant_min is None:
        assert quant_max is not None
        quant_min = 0 if not signed else quant_max - (2**num_bits - 1)
    elif quant_max is None:
        quant_max = 0 if signed and num_bits == 1 else quant_min + (2**num_bits - 1)
        if not signed:
            quant_max = quant_min + (2**num_bits - 1)

    assert quant_min is not None and quant_max is not None
    if quant_max <= quant_min:
        raise ValueError(f"invalid quantization range [{quant_min}, {quant_max}]")
    return int(quant_min), int(quant_max), bool(signed)


def resolve_symmetry(
    symmetric: Optional[bool] = None,
    symmetry: Optional[bool] = None,
    qscheme: Optional[str] = None,
) -> bool:
    if symmetric is not None and symmetry is not None and bool(symmetric) != bool(symmetry):
        raise ValueError("symmetric and symmetry disagree")
    if symmetric is not None:
        requested = bool(symmetric)
    elif symmetry is not None:
        requested = bool(symmetry)
    else:
        requested = None

    if qscheme is not None:
        name = str(qscheme).lower().replace("-", "_")
        if "sym" in name or name in {"per_tensor_symmetric", "per_channel_symmetric"}:
            scheme_symmetric = True
        elif "asym" in name or "affine" in name or "aff" in name:
            scheme_symmetric = False
        else:
            raise ValueError(f"unsupported qscheme {qscheme!r}")
        if requested is not None and requested != scheme_symmetric:
            raise ValueError(
                f"qscheme {qscheme!r} implies symmetric={scheme_symmetric}, "
                f"but symmetric={requested} was requested"
            )
        return scheme_symmetric

    return True if requested is None else requested


def _work_dtype(dtype: torch.dtype) -> torch.dtype:
    if dtype == torch.float64:
        return torch.float64
    return torch.float32


def _canonical_dim(dim: int, ndim: int) -> int:
    resolved = int(dim)
    if resolved < 0:
        resolved += ndim
    if resolved < 0 or resolved >= ndim:
        raise ValueError(f"dim {dim} is out of range for a {ndim}-D tensor")
    return resolved


def normalize_group_size(group_size: Optional[int], length: int) -> int:
    if length <= 0:
        raise ValueError("the quantized dimension must be non-empty")
    if group_size is None:
        return int(length)
    group_size = int(group_size)
    if group_size <= 0:
        raise ValueError("group_size must be positive")
    return group_size


def _mask_from_lengths(
    x: torch.Tensor, lengths: Union[int, Sequence[int], torch.Tensor], dim: int
) -> torch.Tensor:
    length = x.shape[dim]
    moved_shape = x.movedim(dim, -1).shape
    row_shape = tuple(moved_shape[:-1])
    lengths_t = torch.as_tensor(lengths, device=x.device)

    if lengths_t.ndim == 0:
        row_lengths = lengths_t.to(torch.int64).expand(row_shape)
    elif tuple(lengths_t.shape) == row_shape:
        row_lengths = lengths_t.to(torch.int64)
    elif row_shape == () and lengths_t.numel() == 1:
        row_lengths = lengths_t.reshape(())
    elif lengths_t.numel() == length and row_shape == ():
        raise ValueError(
            "lengths for a 1-D tensor must be a scalar valid length, "
            "not a vector of per-position values"
        )
    elif lengths_t.numel() == length:
        raise ValueError(
            "lengths must describe valid lengths for the leading dimensions "
            f"{row_shape}, not the quantized dimension of size {length}"
        )
    else:
        raise ValueError(
            f"lengths shape {tuple(lengths_t.shape)} is incompatible with "
            f"leading shape {row_shape}"
        )

    positions = torch.arange(length, device=x.device).view((1,) * len(row_shape) + (length,))
    moved_mask = positions < row_lengths.unsqueeze(-1)
    return moved_mask.movedim(-1, dim)


def prepare_valid_mask(
    x: torch.Tensor,
    *,
    mask: Optional[torch.Tensor] = None,
    valid_mask: Optional[torch.Tensor] = None,
    padding_mask: Optional[torch.Tensor] = None,
    lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
    dim: int = -1,
) -> torch.Tensor:
    """Build a boolean validity mask without mistaking real zeros for padding."""

    supplied = [item for item in (mask, valid_mask, padding_mask) if item is not None]
    if len(supplied) > 1:
        raise ValueError("pass at most one of mask, valid_mask, or padding_mask")

    if supplied:
        candidate = supplied[0]
        invert = padding_mask is not None and mask is None and valid_mask is None
        candidate = torch.as_tensor(candidate, device=x.device)
        if candidate.dtype != torch.bool:
            candidate = candidate.bool()
        if candidate.shape == x.shape:
            result = candidate.clone()
            return ~result if invert else result
        quant_dim = _canonical_dim(dim, x.ndim)
        if candidate.ndim == 1 and int(candidate.shape[0]) == int(x.shape[quant_dim]):
            view_shape = [1] * x.ndim
            view_shape[quant_dim] = int(x.shape[quant_dim])
            expanded = candidate.reshape(view_shape).expand_as(x)
            return ~expanded if invert else expanded
        try:
            expanded = candidate.expand_as(x)
            return ~expanded if invert else expanded
        except RuntimeError as exc:
            raise ValueError(
                f"validity mask shape {tuple(candidate.shape)} is not "
                f"broadcastable to input shape {tuple(x.shape)}"
            ) from exc

    if lengths is not None:
        return _mask_from_lengths(x, lengths, _canonical_dim(dim, x.ndim))

    return torch.ones_like(x, dtype=torch.bool)


def group_view(
    values: torch.Tensor,
    valid: torch.Tensor,
    *,
    dim: int,
    group_size: int,
) -> Tuple[torch.Tensor, torch.Tensor, Tuple[int, ...], int, int]:
    """Return ``[..., num_groups, group_size]`` views plus padding metadata."""

    moved_values = values.movedim(dim, -1)
    moved_valid = valid.movedim(dim, -1)
    length = int(moved_values.shape[-1])
    group_size = normalize_group_size(group_size, length)
    num_groups = int(math.ceil(length / group_size))
    padded_length = num_groups * group_size
    padding = padded_length - length

    if padding:
        pad_shape = tuple(moved_values.shape[:-1]) + (padding,)
        moved_values = torch.cat(
            [moved_values, moved_values.new_zeros(pad_shape)], dim=-1
        )
        moved_valid = torch.cat(
            [moved_valid, torch.zeros(pad_shape, dtype=torch.bool, device=valid.device)],
            dim=-1,
        )

    leading = tuple(moved_values.shape[:-1])
    grouped_values = moved_values.reshape(*leading, num_groups, group_size)
    grouped_valid = moved_valid.reshape(*leading, num_groups, group_size)
    return grouped_values, grouped_valid, leading, length, padding


def _reduce_group_stats(
    grouped_values: torch.Tensor,
    grouped_valid: torch.Tensor,
    *,
    dim: int,
    reduce_dims: Optional[Union[str, int, Sequence[int]]],
    original_ndim: int,
) -> Tuple[torch.Tensor, torch.Tensor, torch.Tensor]:
    work = grouped_values.to(_work_dtype(grouped_values.dtype))
    mask = grouped_valid
    inf = torch.full_like(work, float("inf"))
    neg_inf = torch.full_like(work, float("-inf"))
    masked_min = torch.where(mask, work, inf)
    masked_max = torch.where(mask, work, neg_inf)

    reduce_name = reduce_dims.lower() if isinstance(reduce_dims, str) else reduce_dims
    if isinstance(reduce_name, str) and (
        reduce_name == "all" or reduce_name in {"channel", "channels"}
    ):
        rows = grouped_values.shape
        flat_values = grouped_values.reshape(-1, rows[-2], rows[-1])
        flat_mask = grouped_valid.reshape(-1, rows[-2], rows[-1])
        work = flat_values.to(_work_dtype(flat_values.dtype))
        masked_min = torch.where(
            flat_mask, work, torch.full_like(work, float("inf"))
        ).amin(dim=(0, 2))
        masked_max = torch.where(
            flat_mask, work, torch.full_like(work, float("-inf"))
        ).amax(dim=(0, 2))
        counts = flat_mask.sum(dim=(0, 2))
        return masked_min, masked_max, counts

    min_values = masked_min.amin(dim=-1)
    max_values = masked_max.amax(dim=-1)
    counts = mask.sum(dim=-1)

    if reduce_name is None or reduce_name == "none":
        return min_values, max_values, counts

    if isinstance(reduce_dims, int):
        axes = [reduce_dims]
    else:
        axes = list(reduce_dims)  # type: ignore[arg-type]

    quant_dim = _canonical_dim(dim, original_ndim)
    lead_original_dims = [index for index in range(original_ndim) if index != quant_dim]
    lead_axes: List[int] = []
    for axis in axes:
        canonical = _canonical_dim(int(axis), original_ndim)
        if canonical == quant_dim:
            # The grouped dimension contributes inside each group already.
            continue
        lead_axes.append(lead_original_dims.index(canonical))

    if lead_axes:
        reduction_axes = tuple(sorted(set(lead_axes)))
        min_values = min_values.amin(dim=reduction_axes)
        max_values = max_values.amax(dim=reduction_axes)
        counts = counts.sum(dim=reduction_axes)
    return min_values, max_values, counts


def compute_qparams_from_stats(
    min_values: torch.Tensor,
    max_values: torch.Tensor,
    counts: torch.Tensor,
    *,
    symmetric: bool,
    quant_min: int,
    quant_max: int,
    group_size: int,
    dim: int = -1,
    fallback_scale: float = 1.0,
    tie_eps: float = 1e-6,
    rounding: str = "half_even",
) -> GroupedQParams:
    """Turn per-group min/max/count statistics into deterministic qparams."""

    work_dtype = _work_dtype(min_values.dtype)
    min_values = min_values.to(work_dtype)
    max_values = max_values.to(work_dtype)
    counts = counts.to(min_values.device)

    empty = counts <= 0
    safe_min = torch.where(empty, torch.zeros_like(min_values), min_values)
    safe_max = torch.where(empty, torch.zeros_like(max_values), max_values)
    all_zero = (~empty) & (safe_min == 0) & (safe_max == 0)
    constant_nonzero = (~empty) & (~all_zero) & (safe_min == safe_max)

    if symmetric:
        max_abs = torch.maximum(safe_min.abs(), safe_max.abs())
        if quant_min < 0 <= quant_max:
            capacity = float(max(1, quant_max))
            zero_point = torch.zeros_like(max_abs, dtype=torch.int64)
        else:
            midpoint = int(round((quant_min + quant_max) / 2.0))
            positive_capacity = max(1, quant_max - midpoint)
            negative_capacity = max(1, midpoint - quant_min)
            capacity = float(max(positive_capacity, negative_capacity))
            zero_point = torch.full_like(max_abs, midpoint, dtype=torch.int64)
        scale = max_abs / capacity
        degenerate = empty | all_zero | (max_abs <= 0)
        scale = torch.where(degenerate, torch.full_like(scale, float(fallback_scale)), scale)
        zero_point = torch.where(
            empty | all_zero,
            torch.zeros_like(zero_point),
            zero_point,
        )
        return GroupedQParams(
            scale=scale,
            zero_point=zero_point,
            quant_min=int(quant_min),
            quant_max=int(quant_max),
            group_size=int(group_size),
            dim=int(dim),
            symmetric=True,
            num_groups=int(scale.shape[-1]),
        )

    low = safe_min
    high = safe_max
    # A constant non-zero group would otherwise yield scale == 0.  Anchoring
    # that range at zero keeps both the constant and real zero representable.
    low = torch.where(constant_nonzero, torch.minimum(low, torch.zeros_like(low)), low)
    high = torch.where(constant_nonzero, torch.maximum(high, torch.zeros_like(high)), high)
    span = high - low
    span = torch.where(span > 0, span, torch.zeros_like(span))
    scale = span / float(quant_max - quant_min)
    scale = torch.where(
        (span <= 0) | empty,
        torch.full_like(scale, float(fallback_scale)),
        scale,
    )

    raw_zero_point = float(quant_min) - low / scale
    zero_point = stable_round(
        raw_zero_point, tie_eps=tie_eps, rounding=rounding
    ).to(torch.int64)
    zero_point = torch.clamp(zero_point, int(quant_min), int(quant_max))
    zero_point = torch.where(
        empty | all_zero,
        torch.zeros_like(zero_point),
        zero_point,
    )

    return GroupedQParams(
        scale=scale,
        zero_point=zero_point,
        quant_min=int(quant_min),
        quant_max=int(quant_max),
        group_size=int(group_size),
        dim=int(dim),
        symmetric=False,
        num_groups=int(scale.shape[-1]),
    )


def _trim_trailing_empty_stats(
    min_values: torch.Tensor,
    max_values: torch.Tensor,
    counts: torch.Tensor,
) -> Tuple[torch.Tensor, torch.Tensor, torch.Tensor]:
    if counts.ndim == 0:
        return min_values, max_values, counts
    flat = counts.reshape(-1, int(counts.shape[-1]))
    used = (flat > 0).any(dim=0)
    if not bool(used.any()):
        return min_values, max_values, counts
    last_used = int(torch.nonzero(used, as_tuple=False).max().item()) + 1
    if last_used >= int(counts.shape[-1]):
        return min_values, max_values, counts
    index = (slice(None),) * (counts.ndim - 1) + (slice(0, last_used),)
    return min_values[index], max_values[index], counts[index]


def calibrate_grouped(
    input: torch.Tensor,
    group_size: Optional[int] = None,
    *,
    dim: int = -1,
    group_dim: Optional[int] = None,
    symmetric: Optional[bool] = None,
    symmetry: Optional[bool] = None,
    qscheme: Optional[str] = None,
    num_bits: int = 8,
    n_bits: Optional[int] = None,
    signed: Optional[bool] = None,
    quant_min: Optional[int] = None,
    quant_max: Optional[int] = None,
    qmin: Optional[int] = None,
    qmax: Optional[int] = None,
    dtype: Optional[Union[str, torch.dtype]] = None,
    mask: Optional[torch.Tensor] = None,
    valid_mask: Optional[torch.Tensor] = None,
    padding_mask: Optional[torch.Tensor] = None,
    lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
    valid_lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
    reduce_dims: Optional[Union[str, int, Sequence[int]]] = "all",
    trim_padding_groups: bool = True,
    fallback_scale: float = 1.0,
    tie_eps: float = 1e-6,
    rounding: str = "half_even",
) -> GroupedQParams:
    """Calibrate deterministic grouped quantization parameters.

    By default statistics are reduced across leading dimensions, matching a
    channel observer.  This makes the result independent of batch sharding and
    padding.  Use ``reduce_dims=None`` for one independent parameter set per
    leading row.
    """

    if input is None or not torch.is_tensor(input):
        raise TypeError("calibrate_grouped expects a torch.Tensor")
    if input.numel() == 0:
        raise ValueError("cannot calibrate an empty tensor")
    if n_bits is not None:
        num_bits = int(n_bits)
    if quant_min is None:
        quant_min = qmin
    if quant_max is None:
        quant_max = qmax
    if lengths is None:
        lengths = valid_lengths
    if group_dim is not None:
        dim = group_dim
    dim = _canonical_dim(dim, input.ndim)
    symmetric = resolve_symmetry(symmetric, symmetry, qscheme)
    quant_min, quant_max, signed = resolve_quant_range(
        num_bits=num_bits,
        signed=signed,
        quant_min=quant_min,
        quant_max=quant_max,
        dtype=dtype,
    )
    del signed

    valid = prepare_valid_mask(
        input,
        mask=mask,
        valid_mask=valid_mask,
        padding_mask=padding_mask,
        lengths=lengths,
        dim=dim,
    )
    grouped_values, grouped_valid, _, _, _ = group_view(
        input.detach(),
        valid & torch.isfinite(input),
        dim=dim,
        group_size=normalize_group_size(group_size, input.shape[dim]),
    )
    min_values, max_values, counts = _reduce_group_stats(
        grouped_values,
        grouped_valid,
        dim=dim,
        reduce_dims=reduce_dims,
        original_ndim=input.ndim,
    )
    if trim_padding_groups:
        min_values, max_values, counts = _trim_trailing_empty_stats(
            min_values, max_values, counts
        )
    return compute_qparams_from_stats(
        min_values,
        max_values,
        counts,
        symmetric=symmetric,
        quant_min=quant_min,
        quant_max=quant_max,
        group_size=normalize_group_size(group_size, input.shape[dim]),
        dim=dim,
        fallback_scale=fallback_scale,
        tie_eps=tie_eps,
        rounding=rounding,
    )


def _pad_or_slice_1d(value: torch.Tensor, groups: int, fill: float, dtype: torch.dtype) -> torch.Tensor:
    if value.ndim != 1:
        raise ValueError("expected a one-dimensional per-group tensor")
    current = int(value.shape[0])
    if current == groups:
        return value
    if current < groups:
        extra = torch.full(
            (groups - current,),
            fill,
            dtype=dtype,
            device=value.device,
        )
        return torch.cat([value, extra], dim=0)
    return value[:groups]


def _align_group_tensor(
    value: torch.Tensor,
    leading: Tuple[int, ...],
    groups: int,
) -> torch.Tensor:
    target = tuple(leading) + (groups,)
    if tuple(value.shape) == target:
        return value
    if value.ndim == 1 and int(value.numel()) > 0:
        viewed = value.reshape((1,) * len(leading) + (int(value.shape[0]),))
        try:
            return viewed.expand(target)
        except RuntimeError as exc:
            raise ValueError(
                f"group parameters of shape {tuple(value.shape)} cannot be "
                f"broadcast to groups with leading shape {leading} and {groups} groups"
            ) from exc
    if value.ndim >= 1 and int(value.shape[-1]) == groups and value.ndim <= len(target):
        value_leading = tuple(value.shape[:-1])
        target_leading = tuple(target[:-1])
        if (
            len(value_leading) <= len(target_leading)
            and target_leading[len(target_leading) - len(value_leading) :]
            == value_leading
        ):
            viewed = value.reshape((1,) * (len(target) - value.ndim) + tuple(value.shape))
            try:
                return viewed.expand(target)
            except RuntimeError:
                pass
    try:
        return value.expand(target)
    except RuntimeError as exc:
        raise ValueError(
            f"group parameters of shape {tuple(value.shape)} cannot be "
            f"broadcast to shape {target}"
        ) from exc


def _prepare_scale_zero_point(
    scale: torch.Tensor,
    zero_point: torch.Tensor,
    *,
    leading: Tuple[int, ...],
    groups: int,
    dtype: torch.dtype,
) -> Tuple[torch.Tensor, torch.Tensor]:
    if not torch.is_tensor(scale) or not torch.is_tensor(zero_point):
        raise TypeError("scale and zero_point must be tensors")
    if scale.shape != zero_point.shape:
        raise ValueError("scale and zero_point shapes must match")

    # Observers that reduce leading dimensions produce a one-dimensional
    # parameter tensor.  A shard padded past the global group boundary may have
    # more local groups; the extra groups are padding-only in normal use.
    if scale.ndim == 1 and int(scale.shape[0]) != groups:
        scale = _pad_or_slice_1d(scale.to(dtype), groups, 1.0, dtype)
        zero_point = _pad_or_slice_1d(
            zero_point.to(torch.int64), groups, 0, torch.int64
        )
    elif scale.ndim > 1 and int(scale.shape[-1]) != groups:
        target_groups = groups
        current = int(scale.shape[-1])
        if current < target_groups:
            pad_shape = tuple(scale.shape[:-1]) + (target_groups - current,)
            scale = torch.cat(
                [scale, torch.ones(pad_shape, dtype=scale.dtype, device=scale.device)],
                dim=-1,
            )
            zero_point = torch.cat(
                [
                    zero_point,
                    torch.zeros(pad_shape, dtype=zero_point.dtype, device=zero_point.device),
                ],
                dim=-1,
            )
        else:
            scale = scale[..., :target_groups]
            zero_point = zero_point[..., :target_groups]

    scale_aligned = _align_group_tensor(scale.to(dtype), leading, groups)
    zero_point_aligned = _align_group_tensor(
        zero_point.to(torch.int64), leading, groups
    )
    return scale_aligned, zero_point_aligned


class _StraightThrough(torch.autograd.Function):
    @staticmethod
    def forward(ctx, x: torch.Tensor, fake: torch.Tensor, valid: torch.Tensor) -> torch.Tensor:
        ctx.save_for_backward(valid)
        return fake

    @staticmethod
    def backward(ctx, grad_output: torch.Tensor):
        (valid,) = ctx.saved_tensors
        return grad_output * valid, None, None


def _fake_quantize_detailed(
    input: torch.Tensor,
    scale: torch.Tensor,
    zero_point: torch.Tensor,
    *,
    group_size: Optional[int],
    dim: int,
    quant_min: int,
    quant_max: int,
    symmetric: bool,
    mask: Optional[torch.Tensor] = None,
    valid_mask: Optional[torch.Tensor] = None,
    padding_mask: Optional[torch.Tensor] = None,
    lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
    valid_lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
    tie_eps: float = 1e-6,
    rounding: str = "half_even",
    ste: bool = True,
) -> FakeQuantResult:
    if input is None or not torch.is_tensor(input):
        raise TypeError("fake quantization expects a torch.Tensor")
    if input.numel() == 0:
        raise ValueError("cannot fake-quantize an empty tensor")
    if lengths is None:
        lengths = valid_lengths
    dim = _canonical_dim(dim, input.ndim)
    valid = prepare_valid_mask(
        input,
        mask=mask,
        valid_mask=valid_mask,
        padding_mask=padding_mask,
        lengths=lengths,
        dim=dim,
    )

    moved = input.movedim(dim, -1)
    length = int(moved.shape[-1])
    group_size = normalize_group_size(group_size, length)
    groups = int(math.ceil(length / group_size))
    leading = tuple(moved.shape[:-1])

    scale_g, zero_g = _prepare_scale_zero_point(
        scale,
        zero_point,
        leading=leading,
        groups=groups,
        dtype=_work_dtype(input.dtype),
    )

    padded_length = groups * group_size
    source = input
    source_valid = valid
    moved_source = source.movedim(dim, -1)
    padding = padded_length - length
    if padding:
        pad_shape = tuple(moved_source.shape[:-1]) + (padding,)
        moved_source = torch.cat(
            [moved_source, moved_source.new_zeros(pad_shape)], dim=-1
        )
        moved_valid = torch.cat(
            [
                valid.movedim(dim, -1),
                torch.zeros(pad_shape, dtype=torch.bool, device=valid.device),
            ],
            dim=-1,
        )
    else:
        moved_valid = valid.movedim(dim, -1)

    work = moved_source.to(_work_dtype(input.dtype))
    scale_expanded = scale_g.reshape(*leading, groups, 1).expand(
        *leading, groups, group_size
    )
    zero_expanded = zero_g.reshape(*leading, groups, 1).expand(
        *leading, groups, group_size
    )
    scale_expanded = scale_expanded.reshape(*leading, padded_length)
    zero_expanded = zero_expanded.reshape(*leading, padded_length)

    grid_values = work / scale_expanded + zero_expanded.to(work.dtype)
    grid = stable_round(grid_values, tie_eps=tie_eps, rounding=rounding)
    nan_values = torch.isnan(work) & moved_valid
    positive_inf = (work == float("inf")) & moved_valid
    negative_inf = (work == float("-inf")) & moved_valid
    grid = torch.where(nan_values, torch.zeros_like(grid), grid)
    grid = torch.where(
        positive_inf, torch.full_like(grid, float(quant_max) + 1.0), grid
    )
    grid = torch.where(
        negative_inf, torch.full_like(grid, float(quant_min) - 1.0), grid
    )
    lower_clamped = (grid < float(quant_min)) & moved_valid
    upper_clamped = (grid > float(quant_max)) & moved_valid
    clamped = torch.clamp(grid, float(quant_min), float(quant_max))
    fake_moved = (clamped - zero_expanded.to(work.dtype)) * scale_expanded
    fake_moved = torch.where(
        moved_valid,
        fake_moved,
        torch.zeros_like(fake_moved),
    )

    grid = torch.where(moved_valid, grid, torch.zeros_like(grid))
    clamped = torch.where(moved_valid, clamped, torch.zeros_like(clamped))
    fake = fake_moved.to(input.dtype).movedim(-1, dim)
    grid = grid.to(torch.int64).movedim(-1, dim)
    clamped_grid = clamped.to(torch.int64).movedim(-1, dim)
    lower_out = lower_clamped.movedim(-1, dim)
    upper_out = upper_clamped.movedim(-1, dim)

    if ste:
        fake = _StraightThrough.apply(input, fake, valid.to(fake.dtype))

    qparams = GroupedQParams(
        scale=scale_g.detach(),
        zero_point=zero_g.detach(),
        quant_min=int(quant_min),
        quant_max=int(quant_max),
        group_size=int(group_size),
        dim=int(dim),
        symmetric=bool(symmetric),
        num_groups=int(scale_g.shape[-1]),
    )
    return FakeQuantResult(
        fake_quantized=fake,
        scale=qparams.scale,
        zero_point=qparams.zero_point,
        quant_min=int(quant_min),
        quant_max=int(quant_max),
        group_size=int(group_size),
        dim=int(dim),
        symmetric=bool(symmetric),
        grid=grid,
        clamped_grid=clamped_grid,
        lower_clamped=lower_out,
        upper_clamped=upper_out,
        valid_mask=valid,
        qparams=qparams,
    )


def fake_quantize_with_qparams(
    input: torch.Tensor,
    scale: torch.Tensor,
    zero_point: torch.Tensor,
    *,
    group_size: Optional[int] = None,
    dim: int = -1,
    group_dim: Optional[int] = None,
    quant_min: int = -128,
    quant_max: int = 127,
    qmin: Optional[int] = None,
    qmax: Optional[int] = None,
    symmetric: bool = True,
    mask: Optional[torch.Tensor] = None,
    valid_mask: Optional[torch.Tensor] = None,
    padding_mask: Optional[torch.Tensor] = None,
    lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
    valid_lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
    tie_eps: float = 1e-6,
    rounding: str = "half_even",
    ste: bool = True,
    return_result: bool = False,
) -> Union[torch.Tensor, FakeQuantResult]:
    if group_dim is not None:
        dim = group_dim
    if qmin is not None:
        quant_min = int(qmin)
    if qmax is not None:
        quant_max = int(qmax)
    result = _fake_quantize_detailed(
        input,
        scale,
        zero_point,
        group_size=group_size,
        dim=dim,
        quant_min=quant_min,
        quant_max=quant_max,
        symmetric=symmetric,
        mask=mask,
        valid_mask=valid_mask,
        padding_mask=padding_mask,
        lengths=lengths,
        valid_lengths=valid_lengths,
        tie_eps=tie_eps,
        rounding=rounding,
        ste=ste,
    )
    return result if return_result else result.fake_quantized


def grouped_fake_quantize(
    input: torch.Tensor,
    group_size: Optional[int] = None,
    *,
    dim: int = -1,
    group_dim: Optional[int] = None,
    symmetric: Optional[bool] = None,
    symmetry: Optional[bool] = None,
    qscheme: Optional[str] = None,
    num_bits: int = 8,
    n_bits: Optional[int] = None,
    signed: Optional[bool] = None,
    quant_min: Optional[int] = None,
    quant_max: Optional[int] = None,
    qmin: Optional[int] = None,
    qmax: Optional[int] = None,
    dtype: Optional[Union[str, torch.dtype]] = None,
    mask: Optional[torch.Tensor] = None,
    valid_mask: Optional[torch.Tensor] = None,
    padding_mask: Optional[torch.Tensor] = None,
    lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
    valid_lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
    reduce_dims: Optional[Union[str, int, Sequence[int]]] = "all",
    trim_padding_groups: bool = True,
    fallback_scale: float = 1.0,
    tie_eps: float = 1e-6,
    rounding: str = "half_even",
    ste: bool = True,
    return_result: bool = False,
    return_qparams: bool = False,
    qparams: Optional[GroupedQParams] = None,
    scale: Optional[torch.Tensor] = None,
    zero_point: Optional[torch.Tensor] = None,
    zero_point_from_calibration: Optional[torch.Tensor] = None,
) -> Union[torch.Tensor, FakeQuantResult, Tuple[torch.Tensor, torch.Tensor, torch.Tensor]]:
    """Calibrate and fake-quantize groups of ``input``.

    The forward pass returns the fake-quantized tensor by default.  Set
    ``return_result=True`` for qparams, the integer grid, and clipping masks.
    """

    if group_dim is not None:
        dim = group_dim
    if n_bits is not None:
        num_bits = int(n_bits)
    if quant_min is None:
        quant_min = qmin
    if quant_max is None:
        quant_max = qmax
    if qparams is None and scale is None:
        params = calibrate_grouped(
            input,
            group_size,
            dim=dim,
            symmetric=symmetric,
            symmetry=symmetry,
            qscheme=qscheme,
            num_bits=num_bits,
            signed=signed,
            quant_min=quant_min,
            quant_max=quant_max,
            dtype=dtype,
            mask=mask,
            valid_mask=valid_mask,
            padding_mask=padding_mask,
            lengths=lengths,
            valid_lengths=valid_lengths,
            reduce_dims=reduce_dims,
            trim_padding_groups=trim_padding_groups,
            fallback_scale=fallback_scale,
            tie_eps=tie_eps,
            rounding=rounding,
        )
    elif qparams is not None:
        params = qparams
    else:
        if zero_point is None:
            zero_point = zero_point_from_calibration
        if zero_point is None:
            raise ValueError("zero_point is required when scale is provided")
        resolved_symmetric = resolve_symmetry(symmetric, symmetry, qscheme)
        resolved_min, resolved_max, _ = resolve_quant_range(
            num_bits=num_bits,
            signed=signed,
            quant_min=quant_min,
            quant_max=quant_max,
            dtype=dtype,
        )
        params = GroupedQParams(
            scale=torch.as_tensor(scale, device=input.device),
            zero_point=torch.as_tensor(zero_point, device=input.device),
            quant_min=resolved_min,
            quant_max=resolved_max,
            group_size=normalize_group_size(group_size, input.shape[dim]),
            dim=_canonical_dim(dim, input.ndim),
            symmetric=resolved_symmetric,
        )

    result = _fake_quantize_detailed(
        input,
        params.scale,
        params.zero_point,
        group_size=params.group_size if group_size is None else group_size,
        dim=params.dim if group_dim is None and dim == -1 else dim,
        quant_min=params.quant_min,
        quant_max=params.quant_max,
        symmetric=params.symmetric,
        mask=mask,
        valid_mask=valid_mask,
        padding_mask=padding_mask,
        lengths=lengths,
        valid_lengths=valid_lengths,
        tie_eps=tie_eps,
        rounding=rounding,
        ste=ste,
    )
    if return_result:
        return result
    if return_qparams:
        return result.fake_quantized, result.scale, result.zero_point
    return result.fake_quantized


def apply_qparams(
    input: torch.Tensor,
    qparams: GroupedQParams,
    *,
    dim: Optional[int] = None,
    group_dim: Optional[int] = None,
    mask: Optional[torch.Tensor] = None,
    valid_mask: Optional[torch.Tensor] = None,
    padding_mask: Optional[torch.Tensor] = None,
    lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
    valid_lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
    tie_eps: float = 1e-6,
    rounding: str = "half_even",
    ste: bool = True,
    return_result: bool = False,
) -> Union[torch.Tensor, FakeQuantResult]:
    if group_dim is not None:
        dim = group_dim
    apply_dim = qparams.dim if dim is None else dim
    result = _fake_quantize_detailed(
        input,
        qparams.scale,
        qparams.zero_point,
        group_size=qparams.group_size,
        dim=apply_dim,
        quant_min=qparams.quant_min,
        quant_max=qparams.quant_max,
        symmetric=qparams.symmetric,
        mask=mask,
        valid_mask=valid_mask,
        padding_mask=padding_mask,
        lengths=lengths,
        valid_lengths=valid_lengths,
        tie_eps=tie_eps,
        rounding=rounding,
        ste=ste,
    )
    return result if return_result else result.fake_quantized


# Common short names.
calibrate = calibrate_grouped
fake_quantize = grouped_fake_quantize
fake_quantize_grouped = grouped_fake_quantize
grouped_fake_quant = grouped_fake_quantize
fake_quantize_per_group = grouped_fake_quantize
quantize_grouped = grouped_fake_quantize


def calibrate_symmetric(input: torch.Tensor, group_size: Optional[int] = None, **kwargs) -> GroupedQParams:
    kwargs["symmetric"] = True
    kwargs.pop("symmetry", None)
    kwargs.pop("qscheme", None)
    return calibrate_grouped(input, group_size, **kwargs)


def calibrate_asymmetric(input: torch.Tensor, group_size: Optional[int] = None, **kwargs) -> GroupedQParams:
    kwargs["symmetric"] = False
    kwargs.pop("symmetry", None)
    kwargs.pop("qscheme", None)
    return calibrate_grouped(input, group_size, **kwargs)


def fake_quantize_symmetric(input: torch.Tensor, group_size: Optional[int] = None, **kwargs):
    kwargs["symmetric"] = True
    kwargs.pop("symmetry", None)
    kwargs.pop("qscheme", None)
    return grouped_fake_quantize(input, group_size, **kwargs)


def fake_quantize_asymmetric(input: torch.Tensor, group_size: Optional[int] = None, **kwargs):
    kwargs["symmetric"] = False
    kwargs.pop("symmetry", None)
    kwargs.pop("qscheme", None)
    return grouped_fake_quantize(input, group_size, **kwargs)
