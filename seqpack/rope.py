"""Rotary position embeddings (RoPE) for packed variable-length streams.

Positions are always supplied explicitly as a 1-D ``position_ids`` tensor, so
there is no fixed-size cos/sin cache to overflow: arbitrarily large position
indices (e.g. beyond 2**31) are supported, and positions naturally reset to
zero at every packed sample boundary when built via
:func:`position_ids_from_cu_seqlens`.
"""

from __future__ import annotations

import torch
from torch import Tensor, nn


class RotaryEmbedding(nn.Module):
    """Computes per-token RoPE cos/sin terms from explicit position ids.

    Args:
        head_dim: Per-head rotary dimension. Must be even.
        base: RoPE frequency base (theta).
    """

    def __init__(self, head_dim: int, base: float = 10000.0) -> None:
        super().__init__()
        if head_dim <= 0 or head_dim % 2 != 0:
            raise ValueError(f"head_dim must be a positive even number, got {head_dim}")
        self.head_dim = head_dim
        self.base = float(base)
        inv_freq = 1.0 / (
            self.base ** (torch.arange(0, head_dim, 2, dtype=torch.float32) / head_dim)
        )
        self.register_buffer("inv_freq", inv_freq, persistent=False)

    def forward(self, position_ids: Tensor) -> tuple[Tensor, Tensor]:
        """Returns ``(cos, sin)`` of shape ``[num_tokens, head_dim]`` (float32).

        ``position_ids`` is a 1-D integer tensor; any non-negative int64 value
        is valid, including extremely large indices, because frequencies are
        computed on the fly instead of being indexed from a cached table.
        """
        if position_ids.dim() != 1:
            raise ValueError(
                f"position_ids must be 1-D [num_tokens], got shape {tuple(position_ids.shape)}"
            )
        freqs = torch.outer(
            position_ids.to(device=self.inv_freq.device, dtype=torch.float32),
            self.inv_freq.to(torch.float32),
        )
        emb = torch.cat((freqs, freqs), dim=-1)
        return emb.cos(), emb.sin()


def rotate_half(x: Tensor) -> Tensor:
    """Rotates the two halves of the last dimension: (x1, x2) -> (-x2, x1)."""
    x1, x2 = x.chunk(2, dim=-1)
    return torch.cat((-x2, x1), dim=-1)


def apply_rotary_pos_emb(x: Tensor, cos: Tensor, sin: Tensor) -> Tensor:
    """Applies RoPE to ``x`` of shape ``[num_tokens, num_heads, head_dim]``.

    ``cos``/``sin`` have shape ``[num_tokens, head_dim]``. Fully
    differentiable with respect to ``x``.
    """
    cos = cos.unsqueeze(1).to(x.dtype)
    sin = sin.unsqueeze(1).to(x.dtype)
    return x * cos + rotate_half(x) * sin


def position_ids_from_cu_seqlens(cu_seqlens: Tensor) -> Tensor:
    """Builds per-token position ids that reset to 0 at every sample start.

    Args:
        cu_seqlens: 1-D cumulative sequence lengths of shape
            ``[num_samples + 1]`` with ``cu_seqlens[0] == 0``. Zero-length
            samples (repeated values) are allowed.

    Returns:
        int64 tensor of shape ``[cu_seqlens[-1]]``.
    """
    if cu_seqlens.dim() != 1 or cu_seqlens.numel() < 1:
        raise ValueError("cu_seqlens must be a 1-D tensor with at least one element")
    cu = cu_seqlens.to(dtype=torch.long)
    lens = cu[1:] - cu[:-1]
    total = int(cu[-1])
    device = cu_seqlens.device
    seg_ids = torch.repeat_interleave(
        torch.arange(lens.numel(), device=device, dtype=torch.long), lens
    )
    positions = torch.arange(total, device=device, dtype=torch.long) - cu[:-1][seg_ids]
    return positions
