"""Numerically stable, shard-at-a-time LayerNorm and RMSNorm kernels.

Both kernels use the same two-pass, shifted-moment scheme:

1. Accumulate ``sum(x - anchor)`` across shards with compensated summation.
2. Re-anchor at the first-pass mean and accumulate the centred second moment
   plus the residual first moment.

The second pass is what keeps a large common offset from destroying the low
bits of a small variance.  Chunks are converted to float64 only one at a time;
no full-width float64 copy of the input is ever created.
"""

from __future__ import annotations

import math

import torch

from ._sharded import ShardedDim, normalize_shards

_F64 = torch.float64

_LAYER_TYPES = frozenset(
    {"layer", "layernorm", "layer_norm", "layer-normal", "ln"}
)
_RMS_TYPES = frozenset(
    {"rms", "rmsnorm", "rms_norm", "rms-normal", "rmnorm"}
)


def _normalize_norm_type(norm_type: str) -> str:
    if not isinstance(norm_type, str):
        raise TypeError("norm_type must be a string")
    key = norm_type.strip().lower()
    if key in _LAYER_TYPES:
        return "layer"
    if key in _RMS_TYPES:
        return "rms"
    raise ValueError(
        f"unknown norm_type {norm_type!r}; expected LayerNorm or RMSNorm"
    )


class _CompensatedAccumulator:
    """Neumaier compensated summation of per-row partial sums."""

    __slots__ = ("total", "compensation")

    def __init__(self, shape: torch.Size, device: torch.device) -> None:
        self.total = torch.zeros(shape, dtype=_F64, device=device)
        self.compensation = torch.zeros(shape, dtype=_F64, device=device)

    def add(self, value: torch.Tensor) -> None:
        new_total = self.total + value
        rounded = torch.where(
            self.total.abs() >= value.abs(),
            (self.total - new_total) + value,
            (value - new_total) + self.total,
        )
        self.compensation = self.compensation + rounded
        self.total = new_total

    def value(self) -> torch.Tensor:
        return self.total + self.compensation


def _row_sum(value: torch.Tensor) -> torch.Tensor:
    """Sum the feature dimension, keeping all leading dimensions."""
    return value.sum(dim=-1)


def _leading_reduce(value: torch.Tensor) -> torch.Tensor:
    """Sum all dimensions except the feature dimension."""
    if value.ndim <= 1:
        return value
    return value.sum(dim=tuple(range(value.ndim - 1)))


class _StreamingNormFunction(torch.autograd.Function):
    @staticmethod
    def forward(
        ctx,
        x: torch.Tensor,
        weight: torch.Tensor | None,
        bias: torch.Tensor | None,
        ranges: tuple[tuple[int, int], ...],
        norm_type: str,
        eps: float,
    ) -> torch.Tensor:
        feature_dim = x.shape[-1]
        if feature_dim <= 0:
            raise ValueError("the normalized dimension must be non-empty")
        lead_shape = x.shape[:-1]
        device = x.device

        anchor = x[..., 0].to(_F64)
        first = _CompensatedAccumulator(lead_shape, device)
        for start, end in ranges:
            if end <= start:
                continue
            chunk = x[..., start:end].to(_F64)
            first.add(_row_sum(chunk - anchor.unsqueeze(-1)))

        mean0 = anchor + first.value() / feature_dim

        residual = _CompensatedAccumulator(lead_shape, device)
        second = _CompensatedAccumulator(lead_shape, device)
        for start, end in ranges:
            if end <= start:
                continue
            chunk = x[..., start:end].to(_F64)
            centred = chunk - mean0.unsqueeze(-1)
            residual.add(_row_sum(centred))
            second.add(_row_sum(centred * centred))

        mean_correction = residual.value() / feature_dim
        mean = mean0 + mean_correction
        actual_shift = mean - mean0
        variance = (
            second.value() / feature_dim
            - 2.0 * actual_shift * mean_correction
            + actual_shift * actual_shift
        ).clamp_min(0.0)

        if norm_type == "layer":
            scale = torch.rsqrt(variance + eps)
        else:
            scale = _stable_inverse_rms(mean, variance, eps)

        out = torch.empty_like(x)
        for start, end in ranges:
            if end <= start:
                continue
            chunk = x[..., start:end].to(_F64)
            normalized = _normalized_chunk(chunk, mean, scale, norm_type)
            if weight is not None:
                normalized = normalized * weight[start:end].to(_F64)
            if bias is not None:
                normalized = normalized + bias[start:end].to(_F64)
            out[..., start:end] = normalized.to(x.dtype)

        weight_sentinel = (
            weight if weight is not None else x.new_empty(0)
        )
        bias_sentinel = bias if bias is not None else x.new_empty(0)
        ctx.save_for_backward(x, weight_sentinel, bias_sentinel, mean, scale)
        ctx.has_weight = weight is not None
        ctx.has_bias = bias is not None
        ctx.ranges = ranges
        ctx.norm_type = norm_type
        ctx.feature_dim = feature_dim
        return out

    @staticmethod
    def backward(ctx, grad_output: torch.Tensor):
        x, weight_sentinel, bias_sentinel, mean, scale = ctx.saved_tensors
        ranges = ctx.ranges
        norm_type = ctx.norm_type
        feature_dim = ctx.feature_dim
        has_weight = ctx.has_weight
        has_bias = ctx.has_bias
        needs_x, needs_weight, needs_bias = ctx.needs_input_grad[:3]

        weight = weight_sentinel if has_weight else None
        bias = bias_sentinel if has_bias else None

        dweight = (
            torch.zeros(feature_dim, dtype=_F64, device=x.device)
            if needs_weight
            else None
        )
        dbias = (
            torch.zeros(feature_dim, dtype=_F64, device=x.device)
            if needs_bias
            else None
        )

        sum_dxhat = _CompensatedAccumulator(x.shape[:-1], x.device)
        sum_dxhat_xhat = _CompensatedAccumulator(x.shape[:-1], x.device)

        for start, end in ranges:
            if end <= start:
                continue
            dout_chunk = grad_output[..., start:end].to(_F64)
            chunk = x[..., start:end].to(_F64)
            xhat = _normalized_chunk(chunk, mean, scale, norm_type)
            dxhat = (
                dout_chunk * weight[start:end].to(_F64)
                if weight is not None
                else dout_chunk
            )
            sum_dxhat.add(_row_sum(dxhat))
            sum_dxhat_xhat.add(_row_sum(dxhat * xhat))

            if dweight is not None:
                dweight[start:end] += _leading_reduce(dout_chunk * xhat)
            if dbias is not None:
                dbias[start:end] += _leading_reduce(dout_chunk)

        if norm_type == "layer":
            mean_dxhat = sum_dxhat.value() / feature_dim
            mean_dxhat_xhat = sum_dxhat_xhat.value() / feature_dim
        else:
            mean_dxhat = None
            mean_dxhat_xhat = sum_dxhat_xhat.value() / feature_dim

        dx_tensor = None
        if needs_x:
            dx_tensor = torch.empty_like(x)

        if dx_tensor is not None:
            for start, end in ranges:
                if end <= start:
                    continue
                dout_chunk = grad_output[..., start:end].to(_F64)
                chunk = x[..., start:end].to(_F64)
                xhat = _normalized_chunk(chunk, mean, scale, norm_type)
                dxhat = (
                    dout_chunk * weight[start:end].to(_F64)
                    if weight is not None
                    else dout_chunk
                )

                if norm_type == "layer":
                    inner = dxhat - mean_dxhat.unsqueeze(-1) - (
                        xhat * mean_dxhat_xhat.unsqueeze(-1)
                    )
                else:
                    inner = dxhat - xhat * mean_dxhat_xhat.unsqueeze(-1)
                dx_chunk = scale.unsqueeze(-1) * inner
                dx_tensor[..., start:end] = dx_chunk.to(x.dtype)

        dweight_out = (
            dweight.to(weight.dtype) if dweight is not None and weight is not None else None
        )
        dbias_out = (
            dbias.to(bias.dtype) if dbias is not None and bias is not None else None
        )
        return dx_tensor, dweight_out, dbias_out, None, None, None


def _normalized_chunk(
    chunk: torch.Tensor,
    mean: torch.Tensor,
    scale: torch.Tensor,
    norm_type: str,
) -> torch.Tensor:
    if norm_type == "layer":
        return (chunk - mean.unsqueeze(-1)) * scale.unsqueeze(-1)
    return chunk * scale.unsqueeze(-1)


def _stable_inverse_rms(
    mean: torch.Tensor, variance: torch.Tensor, eps: float
) -> torch.Tensor:
    """Return ``1 / sqrt(mean(x^2) + eps)`` from mean and variance.

    ``hypot(mean, std)`` avoids overflow and the small/large branches below
    avoid both ``eps / tiny`` overflow and ``inf + eps`` round-off.
    """
    std = torch.sqrt(variance.clamp_min(0.0))
    base = torch.hypot(mean, std)
    if eps == 0.0:
        rms = base
    else:
        large = base >= 1.0
        rms_large = base * torch.sqrt(1.0 + eps / (base * base))
        rms_small = torch.sqrt(base * base + eps)
        rms = torch.where(large, rms_large, rms_small)
    return torch.where(rms != 0.0, 1.0 / rms, torch.full_like(rms, math.inf))


def _canonical_dim(dim: int, ndim: int) -> int:
    if not isinstance(dim, int) or isinstance(dim, bool):
        raise TypeError("dim must be an integer")
    if dim < -ndim or dim >= ndim:
        raise IndexError(
            f"dimension {dim} is out of range for a {ndim}-D tensor"
        )
    return dim % ndim


def _resolve_inputs(
    x: torch.Tensor,
    weight: torch.Tensor | None,
    bias: torch.Tensor | None,
    dim: int,
) -> tuple[torch.Tensor, torch.Tensor | None, torch.Tensor | None, int]:
    if not torch.is_tensor(x):
        raise TypeError("x must be a torch.Tensor")
    if not x.is_floating_point():
        raise TypeError("x must have a floating-point dtype")
    if x.ndim == 0:
        raise ValueError("x must have at least one dimension")

    dim = _canonical_dim(dim, x.ndim)
    if dim != x.ndim - 1:
        x = x.movedim(dim, -1)

    feature_dim = x.shape[-1]
    if weight is not None:
        if not torch.is_tensor(weight):
            raise TypeError("weight must be a torch.Tensor or None")
        if weight.numel() != feature_dim:
            raise ValueError(
                f"weight has {weight.numel()} elements, expected {feature_dim}"
            )
        weight = weight.reshape(-1)
    if bias is not None:
        if not torch.is_tensor(bias):
            raise TypeError("bias must be a torch.Tensor or None")
        if bias.numel() != feature_dim:
            raise ValueError(
                f"bias has {bias.numel()} elements, expected {feature_dim}"
            )
        bias = bias.reshape(-1)
    return x, weight, bias, dim


def _run(
    x: torch.Tensor,
    shard_sizes,
    weight: torch.Tensor | None,
    bias: torch.Tensor | None,
    eps: float,
    norm_type: str,
    dim: int,
    max_shard_size: int | None,
    shards,
    chunk_size: int | None,
) -> torch.Tensor:
    if shard_sizes is None and shards is not None:
        shard_sizes = shards
    elif shard_sizes is not None and shards is not None:
        raise ValueError("pass either shard_sizes or shards, not both")

    if chunk_size is not None:
        max_shard_size = chunk_size

    x, weight, bias, original_dim = _resolve_inputs(x, weight, bias, dim)
    feature_dim = x.shape[-1]
    if feature_dim <= 0:
        raise ValueError("the normalized dimension must be non-empty")

    partition = normalize_shards(
        shard_sizes, feature_dim, max_shard_size=max_shard_size
    )
    eps = float(eps)
    if eps < 0.0:
        raise ValueError("eps must be non-negative")

    output = _StreamingNormFunction.apply(
        x, weight, bias, partition.ranges(), norm_type, eps
    )
    if original_dim != x.ndim - 1:
        output = output.movedim(-1, original_dim)
    return output


def streaming_layer_norm(
    x: torch.Tensor,
    shard_sizes=None,
    weight: torch.Tensor | None = None,
    bias: torch.Tensor | None = None,
    eps: float = 1e-5,
    *,
    dim: int = -1,
    max_shard_size: int | None = 4096,
    shards=None,
    chunk_size: int | None = None,
) -> torch.Tensor:
    """LayerNorm computed one ShardedDim slice at a time.

    ``shard_sizes`` may be a :class:`ShardedDim`, shard lengths, boundaries,
    or half-open ranges.  The normalized dimension is ``dim`` (last by
    default).  All statistics are accumulated in float64.
    """
    return _run(
        x,
        shard_sizes,
        weight,
        bias,
        eps,
        "layer",
        dim,
        max_shard_size,
        shards,
        chunk_size,
    )


def streaming_rms_norm(
    x: torch.Tensor,
    shard_sizes=None,
    weight: torch.Tensor | None = None,
    bias: torch.Tensor | None = None,
    eps: float = 1e-5,
    *,
    dim: int = -1,
    max_shard_size: int | None = 4096,
    shards=None,
    chunk_size: int | None = None,
) -> torch.Tensor:
    """RMSNorm computed one ShardedDim slice at a time."""
    return _run(
        x,
        shard_sizes,
        weight,
        bias,
        eps,
        "rms",
        dim,
        max_shard_size,
        shards,
        chunk_size,
    )


def streaming_norm(
    x: torch.Tensor,
    shard_sizes=None,
    weight: torch.Tensor | None = None,
    bias: torch.Tensor | None = None,
    eps: float = 1e-5,
    *,
    norm_type: str = "layer",
    dim: int = -1,
    max_shard_size: int | None = 4096,
    shards=None,
    chunk_size: int | None = None,
) -> torch.Tensor:
    """Unified entry point selected by ``norm_type``."""
    return _run(
        x,
        shard_sizes,
        weight,
        bias,
        eps,
        _normalize_norm_type(norm_type),
        dim,
        max_shard_size,
        shards,
        chunk_size,
    )


layer_norm = streaming_layer_norm
rms_norm = streaming_rms_norm
sharded_layer_norm = streaming_layer_norm
sharded_rms_norm = streaming_rms_norm
streaming_layernorm = streaming_layer_norm
streaming_rmsnorm = streaming_rms_norm
chunked_layer_norm = streaming_layer_norm
chunked_rms_norm = streaming_rms_norm


__all__ = [
    "ShardedDim",
    "streaming_layer_norm",
    "streaming_rms_norm",
    "streaming_norm",
    "layer_norm",
    "rms_norm",
    "sharded_layer_norm",
    "sharded_rms_norm",
    "streaming_layernorm",
    "streaming_rmsnorm",
    "chunked_layer_norm",
    "chunked_rms_norm",
]
