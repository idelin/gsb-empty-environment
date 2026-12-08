"""``torch.nn.Module`` wrappers around the streaming normalization kernels."""

from __future__ import annotations

import math

import torch
from torch import nn

from ._functional import (
    _normalize_norm_type,
    streaming_layer_norm,
    streaming_rms_norm,
)
from ._sharded import ShardedDim, normalize_shards


class StreamingNorm(nn.Module):
    """LayerNorm or RMSNorm over a normalized dimension split into shards.

    Parameters
    ----------
    normalized_shape:
        Feature size (int or one-element sequence), or the trailing tensor
        shape that is flattened into the normalized feature space.
    norm_type:
        ``"layer"`` / ``"layernorm"`` or ``"rms"`` / ``"rmsnorm"``.
    eps:
        Added to the variance (LayerNorm) or mean square (RMSNorm).
    elementwise_affine:
        Learn ``weight`` (and optionally ``bias``).
    bias:
        Learn an additive bias in addition to ``weight``.  RMSNorm call sites
        often set this to ``False``.
    shard_sizes:
        Optional fixed :class:`ShardedDim` description.  When omitted, each
        forward call uses ``max_shard_size`` unless an override is supplied.
    max_shard_size:
        Upper bound on a shard's feature width when no explicit partition was
        supplied.  ``None`` means a single full-width shard.
    shard_dim:
        Dimension to normalize and shard when ``normalized_shape`` is a single
        size.  Defaults to the last dimension.
    """

    def __init__(
        self,
        normalized_shape,
        norm_type: str = "layer",
        eps: float = 1e-5,
        elementwise_affine: bool = True,
        bias: bool | None = None,
        shard_sizes=None,
        max_shard_size: int | None = 4096,
        shard_dim: int = -1,
        *,
        dim: int | None = None,
        mode: str | None = None,
        shards=None,
        chunk_size: int | None = None,
        device=None,
        dtype=None,
    ) -> None:
        super().__init__()
        if shard_sizes is not None and shards is not None:
            raise ValueError("pass either shard_sizes or shards, not both")
        if shard_sizes is None and shards is not None:
            shard_sizes = shards
        if chunk_size is not None:
            if shard_sizes is not None:
                raise ValueError("pass either shard_sizes or chunk_size, not both")
            max_shard_size = chunk_size
        if mode is not None:
            canonical_mode = _normalize_norm_type(mode)
            if norm_type != "layer" and _normalize_norm_type(norm_type) != canonical_mode:
                raise ValueError("norm_type and mode disagree")
            norm_type = canonical_mode
        if dim is not None and dim != shard_dim:
            raise ValueError("dim and shard_dim disagree")
        if not isinstance(shard_dim, int) or isinstance(shard_dim, bool):
            raise TypeError("shard_dim must be an integer")

        if isinstance(normalized_shape, int):
            shape = (normalized_shape,)
        else:
            try:
                shape = tuple(int(value) for value in normalized_shape)
            except TypeError as exc:
                raise TypeError(
                    "normalized_shape must be an int or a sequence of ints"
                ) from exc
        if not shape:
            raise ValueError("normalized_shape must not be empty")
        if any(size <= 0 for size in shape):
            raise ValueError("normalized_shape entries must be positive")

        self.normalized_shape = shape
        self.norm_type = _normalize_norm_type(norm_type)
        self.eps = float(eps)
        if self.eps < 0.0:
            raise ValueError("eps must be non-negative")
        self.elementwise_affine = bool(elementwise_affine)
        self.max_shard_size = max_shard_size
        self._feature_dim = math.prod(shape)
        self.dim = shard_dim
        self.shard_dim = shard_dim

        if self.elementwise_affine:
            self.weight = nn.Parameter(
                torch.empty(shape, device=device, dtype=dtype)
            )
            use_bias = self.norm_type == "layer" if bias is None else bool(bias)
            if use_bias:
                self.bias = nn.Parameter(
                    torch.empty(shape, device=device, dtype=dtype)
                )
            else:
                self.register_parameter("bias", None)
        else:
            self.register_parameter("weight", None)
            self.register_parameter("bias", None)
        self.reset_parameters()

        if shard_sizes is None:
            self._partition = None
        else:
            self._partition = normalize_shards(
                shard_sizes,
                self._feature_dim,
                max_shard_size=None,
            )

    def reset_parameters(self) -> None:
        if self.weight is not None:
            nn.init.ones_(self.weight)
        if self.bias is not None:
            nn.init.zeros_(self.bias)

    @property
    def shard_sizes(self) -> tuple[int, ...] | None:
        return None if self._partition is None else self._partition.sizes

    @shard_sizes.setter
    def shard_sizes(self, value) -> None:
        self._partition = (
            None
            if value is None
            else normalize_shards(value, self._feature_dim, max_shard_size=None)
        )

    @property
    def partition(self):
        return self._partition

    def _flatten_input(self, x: torch.Tensor) -> tuple[torch.Tensor, bool]:
        if not torch.is_tensor(x):
            raise TypeError("x must be a torch.Tensor")
        if x.ndim == 0:
            raise ValueError("x must have at least one dimension")
        shape = self.normalized_shape
        if len(shape) == 1:
            if self.dim < -x.ndim or self.dim >= x.ndim:
                raise IndexError(
                    f"shard_dim {self.dim} is out of range for a {x.ndim}-D tensor"
                )
            target_dim = self.dim % x.ndim
            if x.shape[target_dim] != shape[0]:
                raise ValueError(
                    f"expected dimension {target_dim} to be {shape[0]}, "
                    f"got {x.shape[target_dim]}"
                )
            return x, False
        if self.dim not in (-1, -len(shape)):
            raise NotImplementedError(
                "multi-dimensional normalized_shape requires shard_dim=-1"
            )
        if tuple(x.shape[-len(shape):]) != shape:
            raise ValueError(
                f"expected trailing shape {shape}, got {tuple(x.shape[-len(shape):])}"
            )
        flat = x.reshape(*x.shape[: -len(shape)], self._feature_dim)
        return flat, True

    def forward(
        self,
        x: torch.Tensor,
        shard_sizes=None,
        chunk_size: int | None = None,
        *,
        shards=None,
    ) -> torch.Tensor:
        if shard_sizes is not None and shards is not None:
            raise ValueError("pass either shard_sizes or shards, not both")
        if shard_sizes is None and shards is not None:
            shard_sizes = shards
        flat, needs_reshape = self._flatten_input(x)
        if shard_sizes is not None:
            if chunk_size is not None:
                raise ValueError("pass either shard_sizes or chunk_size, not both")
            partition_spec = shard_sizes
            max_shard_size = None
        elif chunk_size is not None:
            partition_spec = None
            max_shard_size = chunk_size
        elif self._partition is not None:
            partition_spec = self._partition
            max_shard_size = None
        else:
            partition_spec = None
            max_shard_size = self.max_shard_size

        weight = self.weight.reshape(-1) if self.weight is not None else None
        bias = self.bias.reshape(-1) if self.bias is not None else None
        kernel = (
            streaming_layer_norm
            if self.norm_type == "layer"
            else streaming_rms_norm
        )
        output = kernel(
            flat,
            partition_spec,
            weight,
            bias,
            self.eps,
            dim=self.dim if not needs_reshape else -1,
            max_shard_size=max_shard_size,
        )
        if needs_reshape:
            output = output.reshape(x.shape)
        return output

    def extra_repr(self) -> str:
        parts = [
            f"normalized_shape={self.normalized_shape}",
            f"norm_type={self.norm_type!r}",
            f"eps={self.eps}",
            f"elementwise_affine={self.elementwise_affine}",
        ]
        if self._partition is not None:
            parts.append(f"shard_sizes={self._partition.sizes}")
        else:
            parts.append(f"max_shard_size={self.max_shard_size}")
        return ", ".join(parts)


class StreamingLayerNorm(StreamingNorm):
    def __init__(
        self,
        normalized_shape,
        eps: float = 1e-5,
        elementwise_affine: bool = True,
        bias: bool = True,
        shard_sizes=None,
        max_shard_size: int | None = 4096,
        shard_dim: int = -1,
        *,
        dim: int | None = None,
        mode: str | None = None,
        shards=None,
        chunk_size: int | None = None,
        device=None,
        dtype=None,
    ) -> None:
        super().__init__(
            normalized_shape,
            norm_type="layer",
            eps=eps,
            elementwise_affine=elementwise_affine,
            bias=bias,
            shard_sizes=shard_sizes,
            max_shard_size=max_shard_size,
            shard_dim=shard_dim,
            dim=dim,
            mode=mode,
            shards=shards,
            chunk_size=chunk_size,
            device=device,
            dtype=dtype,
        )


class StreamingRMSNorm(StreamingNorm):
    def __init__(
        self,
        normalized_shape,
        eps: float = 1e-5,
        elementwise_affine: bool = True,
        bias: bool = False,
        shard_sizes=None,
        max_shard_size: int | None = 4096,
        shard_dim: int = -1,
        *,
        dim: int | None = None,
        mode: str | None = None,
        shards=None,
        chunk_size: int | None = None,
        device=None,
        dtype=None,
    ) -> None:
        super().__init__(
            normalized_shape,
            norm_type="rms",
            eps=eps,
            elementwise_affine=elementwise_affine,
            bias=bias,
            shard_sizes=shard_sizes,
            max_shard_size=max_shard_size,
            shard_dim=shard_dim,
            dim=dim,
            mode=mode,
            shards=shards,
            chunk_size=chunk_size,
            device=device,
            dtype=dtype,
        )


ChunkedLayerNorm = StreamingLayerNorm
ChunkedRMSNorm = StreamingRMSNorm
ShardedLayerNorm = StreamingLayerNorm
ShardedRMSNorm = StreamingRMSNorm
ShardedNorm = StreamingNorm
LayerNorm = StreamingLayerNorm
RMSNorm = StreamingRMSNorm
SequenceParallelNorm = StreamingNorm
StreamingNormalization = StreamingNorm


__all__ = [
    "StreamingNorm",
    "StreamingLayerNorm",
    "StreamingRMSNorm",
    "ChunkedLayerNorm",
    "ChunkedRMSNorm",
    "ShardedLayerNorm",
    "ShardedRMSNorm",
    "ShardedNorm",
    "LayerNorm",
    "RMSNorm",
    "SequenceParallelNorm",
    "StreamingNormalization",
    "ShardedDim",
]
