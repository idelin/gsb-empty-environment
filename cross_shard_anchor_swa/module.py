"""PyTorch module wrappers for cross-shard anchor sliding-window attention."""

from __future__ import annotations

from typing import Optional, Sequence, Tuple, Union

import torch
from torch import nn

from .functional import (
    cross_shard_anchor_sliding_window_attention,
    cross_shard_attention_from_shards,
)
from .kernel import COOAttentionWeights


class CrossShardAnchorSlidingWindowAttention(nn.Module):
    """Differentiable cross-shard anchor + sliding-window attention module.

    Holds no parameters itself; it is the sharded equivalent of a full
    causal anchor-sliding-window attention.  All sharding/tiling knobs have
    constructor defaults and can be overridden per forward call.
    """

    def __init__(
        self,
        anchor_len: int,
        window: int,
        *,
        scale: Optional[float] = None,
        shard_sizes: Optional[Sequence[int]] = None,
        num_shards: Optional[int] = None,
        shard_size: Optional[int] = None,
        q_block: int = 64,
        kv_block: int = 128,
        layout: str = "BHSD",
    ) -> None:
        super().__init__()
        if int(anchor_len) < 0:
            raise ValueError("anchor_len must be >= 0")
        if int(window) < 1:
            raise ValueError("window must be >= 1")
        self.anchor_len = int(anchor_len)
        self.window = int(window)
        self.scale = scale
        self.shard_sizes = shard_sizes
        self.num_shards = num_shards
        self.shard_size = shard_size
        self.q_block = int(q_block)
        self.kv_block = int(kv_block)
        self.layout = layout

    def forward(
        self,
        query: torch.Tensor,
        key: torch.Tensor,
        value: torch.Tensor,
        *,
        valid_mask: Optional[torch.Tensor] = None,
        shard_sizes: Optional[Sequence[int]] = None,
        num_shards: Optional[int] = None,
        shard_size: Optional[int] = None,
        return_attention_weights: bool = False,
        tile_observer=None,
    ) -> Union[torch.Tensor, Tuple[torch.Tensor, COOAttentionWeights]]:
        return cross_shard_anchor_sliding_window_attention(
            query,
            key,
            value,
            self.anchor_len,
            self.window,
            shard_sizes=self.shard_sizes if shard_sizes is None else shard_sizes,
            num_shards=self.num_shards if num_shards is None else num_shards,
            shard_size=self.shard_size if shard_size is None else shard_size,
            scale=self.scale,
            q_block=self.q_block,
            kv_block=self.kv_block,
            layout=self.layout,
            valid_mask=valid_mask,
            return_attention_weights=return_attention_weights,
            tile_observer=tile_observer,
        )

    def forward_shards(
        self,
        query_shards: Sequence[torch.Tensor],
        key_shards: Sequence[torch.Tensor],
        value_shards: Sequence[torch.Tensor],
        bounds: Sequence[Tuple[int, int]],
        *,
        valid_mask: Optional[torch.Tensor] = None,
        tile_observer=None,
    ) -> list[torch.Tensor]:
        """Run the kernel on already-sharded per-shard ``(B,H,L,D)`` tensors."""
        return cross_shard_attention_from_shards(
            query_shards,
            key_shards,
            value_shards,
            bounds,
            anchor_len=self.anchor_len,
            window=self.window,
            scale=self.scale,
            q_block=self.q_block,
            kv_block=self.kv_block,
            valid_mask=valid_mask,
            tile_observer=tile_observer,
        )

    def extra_repr(self) -> str:
        return (
            f"anchor_len={self.anchor_len}, window={self.window}, "
            f"q_block={self.q_block}, kv_block={self.kv_block}, layout={self.layout!r}"
        )


class AnchorSlidingWindowAttention(nn.Module):
    """Drop-in multi-head attention layer with Q/K/V/O projections.

    Input/output shape is ``(B, S, hidden_size)`` (standard ``BSHD``-style
    token layout).  The attention core is the cross-shard bounded kernel; this
    wrapper exists so end-to-end checks can compare output, input gradients
    and all projection-weight/bias gradients against the full-sequence
    reference with identical parameters.
    """

    def __init__(
        self,
        hidden_size: int,
        num_heads: int,
        anchor_len: int,
        window: int,
        *,
        head_dim: Optional[int] = None,
        qkv_bias: bool = True,
        out_bias: bool = True,
        scale: Optional[float] = None,
        shard_sizes: Optional[Sequence[int]] = None,
        num_shards: Optional[int] = None,
        shard_size: Optional[int] = None,
        q_block: int = 64,
        kv_block: int = 128,
    ) -> None:
        super().__init__()
        if hidden_size < 1 or num_heads < 1:
            raise ValueError("hidden_size and num_heads must be positive")
        if head_dim is None:
            if hidden_size % num_heads != 0:
                raise ValueError(
                    "hidden_size must be divisible by num_heads when head_dim is unset"
                )
            head_dim = hidden_size // num_heads
        inner_size = num_heads * head_dim
        self.hidden_size = int(hidden_size)
        self.num_heads = int(num_heads)
        self.head_dim = int(head_dim)
        self.inner_size = int(inner_size)
        self.anchor_len = int(anchor_len)
        self.window = int(window)
        self.scale = scale
        self.shard_sizes = shard_sizes
        self.num_shards = num_shards
        self.shard_size = shard_size
        self.q_block = int(q_block)
        self.kv_block = int(kv_block)

        self.q_proj = nn.Linear(hidden_size, inner_size, bias=qkv_bias)
        self.k_proj = nn.Linear(hidden_size, inner_size, bias=qkv_bias)
        self.v_proj = nn.Linear(hidden_size, inner_size, bias=qkv_bias)
        self.out_proj = nn.Linear(inner_size, hidden_size, bias=out_bias)

    def _project(self, x: torch.Tensor, projection: nn.Linear) -> torch.Tensor:
        batch, seq_len, _ = x.shape
        projected = projection(x)
        return (
            projected.view(batch, seq_len, self.num_heads, self.head_dim)
            .transpose(1, 2)
        )

    def forward(
        self,
        x: torch.Tensor,
        *,
        valid_mask: Optional[torch.Tensor] = None,
        shard_sizes: Optional[Sequence[int]] = None,
        num_shards: Optional[int] = None,
        shard_size: Optional[int] = None,
    ) -> torch.Tensor:
        if x.ndim != 3:
            raise ValueError("AnchorSlidingWindowAttention expects x of shape (B, S, H)")
        query = self._project(x, self.q_proj)
        key = self._project(x, self.k_proj)
        value = self._project(x, self.v_proj)
        attention = cross_shard_anchor_sliding_window_attention(
            query,
            key,
            value,
            self.anchor_len,
            self.window,
            shard_sizes=self.shard_sizes if shard_sizes is None else shard_sizes,
            num_shards=self.num_shards if num_shards is None else num_shards,
            shard_size=self.shard_size if shard_size is None else shard_size,
            scale=self.scale,
            q_block=self.q_block,
            kv_block=self.kv_block,
            layout="BHSD",
            valid_mask=valid_mask,
        )
        batch, seq_len, _, _ = x.shape
        attention = attention.transpose(1, 2).reshape(
            batch, seq_len, self.inner_size
        )
        return self.out_proj(attention)

    def extra_repr(self) -> str:
        return (
            f"hidden_size={self.hidden_size}, num_heads={self.num_heads}, "
            f"head_dim={self.head_dim}, anchor_len={self.anchor_len}, window={self.window}"
        )
