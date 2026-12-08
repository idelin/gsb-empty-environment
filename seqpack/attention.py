"""Packed causal self-attention over a 1-D stream of concatenated samples.

The packed stream is described solely by ``cu_seqlens`` (cumulative sequence
lengths). Attention is computed independently per sample segment, so no
cross-sample attention leakage can occur and no full-size
``total_tokens x total_tokens`` mask matrix is ever constructed -- only
per-segment ``L_i x L_i`` causal masks, which keeps peak memory at
``sum(L_i ** 2)`` instead of the padded dense baseline's
``batch * max_len ** 2``.
"""

from __future__ import annotations

import math

import torch
from torch import Tensor, nn

from .rope import RotaryEmbedding, apply_rotary_pos_emb, position_ids_from_cu_seqlens


def cu_seqlens_from_seqlens(
    seqlens, dtype: torch.dtype = torch.int64, device=None
) -> Tensor:
    """Builds cumulative sequence lengths ``[0, l0, l0+l1, ...]`` from lengths.

    Zero lengths are preserved, producing repeated cumulative values that
    denote empty sample slots.
    """
    if isinstance(seqlens, Tensor):
        lens = seqlens.to(device=device, dtype=torch.long)
    else:
        lens = torch.tensor(list(seqlens), dtype=torch.long, device=device)
    if lens.dim() != 1:
        raise ValueError("seqlens must be a 1-D collection of lengths")
    if bool((lens < 0).any()):
        raise ValueError("seqlens must be non-negative")
    cu = torch.zeros(lens.numel() + 1, dtype=torch.long, device=lens.device)
    if lens.numel() > 0:
        torch.cumsum(lens, dim=0, out=cu[1:])
    return cu.to(dtype)


def validate_cu_seqlens(cu_seqlens: Tensor, total_tokens: int) -> None:
    """Checks that ``cu_seqlens`` is a valid boundary descriptor."""
    if cu_seqlens.dim() != 1 or cu_seqlens.numel() < 1:
        raise ValueError("cu_seqlens must be a 1-D tensor with at least one element")
    if int(cu_seqlens[0]) != 0:
        raise ValueError("cu_seqlens must start with 0")
    if int(cu_seqlens[-1]) != int(total_tokens):
        raise ValueError(
            f"cu_seqlens[-1] ({int(cu_seqlens[-1])}) must equal the number of "
            f"tokens ({int(total_tokens)})"
        )
    if bool((cu_seqlens[1:] < cu_seqlens[:-1]).any()):
        raise ValueError("cu_seqlens must be non-decreasing")


def packed_causal_attention(
    q: Tensor,
    k: Tensor,
    v: Tensor,
    cu_seqlens: Tensor,
    scale: float | None = None,
) -> Tensor:
    """Causal attention over packed segments without a global mask matrix.

    Args:
        q: ``[total_tokens, num_heads, head_dim]``
        k: ``[total_tokens, num_kv_heads, head_dim]``
        v: ``[total_tokens, num_kv_heads, head_dim]``
        cu_seqlens: ``[num_samples + 1]`` cumulative boundaries. Empty
            segments (length 0) are skipped; length-1 segments short-circuit.
        scale: Optional softmax scale, defaults to ``1 / sqrt(head_dim)``.

    Returns:
        Tensor of shape ``[total_tokens, num_heads, head_dim]`` in the same
        token order as the input stream.
    """
    cu_seqlens = torch.as_tensor(cu_seqlens, device=q.device)
    if q.dim() != 3 or k.dim() != 3 or v.dim() != 3:
        raise ValueError("q, k, v must be [total_tokens, num_heads, head_dim]")
    total, num_heads, head_dim = q.shape
    num_kv_heads = k.shape[1]
    if k.shape[0] != total or v.shape[0] != total or v.shape[1] != num_kv_heads:
        raise ValueError("q, k, v token/head dimensions are inconsistent")
    if num_heads % num_kv_heads != 0:
        raise ValueError(
            f"num_heads ({num_heads}) must be divisible by num_kv_heads ({num_kv_heads})"
        )
    validate_cu_seqlens(cu_seqlens, total)
    if scale is None:
        scale = 1.0 / math.sqrt(head_dim)

    bounds = [int(b) for b in cu_seqlens.tolist()]
    groups = num_heads // num_kv_heads
    chunks: list[Tensor] = []
    mask_cache: dict[int, Tensor] = {}

    for i in range(len(bounds) - 1):
        start, end = bounds[i], bounds[i + 1]
        seg_len = end - start
        if seg_len == 0:
            continue
        # [heads, seg_len, head_dim]
        q_i = q[start:end].transpose(0, 1)
        k_i = k[start:end].transpose(0, 1)
        v_i = v[start:end].transpose(0, 1)
        if groups != 1:
            k_i = k_i.repeat_interleave(groups, dim=0)
            v_i = v_i.repeat_interleave(groups, dim=0)
        scores = torch.matmul(q_i, k_i.transpose(-1, -2)) * scale
        if seg_len > 1:
            mask = mask_cache.get(seg_len)
            if mask is None:
                mask = torch.triu(
                    torch.ones(seg_len, seg_len, dtype=torch.bool, device=q.device),
                    diagonal=1,
                )
                mask_cache[seg_len] = mask
            scores = scores.masked_fill(mask, float("-inf"))
        attn = torch.softmax(scores, dim=-1, dtype=torch.float32).to(v.dtype)
        chunks.append(torch.matmul(attn, v_i))

    if not chunks:
        return q.new_zeros((0, num_heads, head_dim))
    # Concatenate along the token axis, then restore [tokens, heads, dim].
    return torch.cat(chunks, dim=1).transpose(0, 1).contiguous()


class PackedCausalSelfAttention(nn.Module):
    """Causal self-attention with RoPE over a packed variable-length stream.

    Args:
        hidden_size: Model hidden dimension.
        num_heads: Number of query attention heads.
        num_kv_heads: Number of key/value heads (GQA); defaults to
            ``num_heads`` (MHA).
        rope_theta: RoPE frequency base.
        bias: Whether projections use bias.
    """

    def __init__(
        self,
        hidden_size: int,
        num_heads: int,
        num_kv_heads: int | None = None,
        rope_theta: float = 10000.0,
        bias: bool = False,
    ) -> None:
        super().__init__()
        if hidden_size <= 0 or num_heads <= 0:
            raise ValueError("hidden_size and num_heads must be positive")
        if hidden_size % num_heads != 0:
            raise ValueError(
                f"hidden_size ({hidden_size}) must be divisible by num_heads ({num_heads})"
            )
        if num_kv_heads is None:
            num_kv_heads = num_heads
        if num_kv_heads <= 0 or num_heads % num_kv_heads != 0:
            raise ValueError(
                f"num_heads ({num_heads}) must be divisible by num_kv_heads ({num_kv_heads})"
            )
        self.hidden_size = hidden_size
        self.num_heads = num_heads
        self.num_kv_heads = num_kv_heads
        self.head_dim = hidden_size // num_heads

        self.q_proj = nn.Linear(hidden_size, num_heads * self.head_dim, bias=bias)
        self.k_proj = nn.Linear(hidden_size, num_kv_heads * self.head_dim, bias=bias)
        self.v_proj = nn.Linear(hidden_size, num_kv_heads * self.head_dim, bias=bias)
        self.o_proj = nn.Linear(num_heads * self.head_dim, hidden_size, bias=bias)
        self.rotary = RotaryEmbedding(self.head_dim, base=rope_theta)

    def forward(
        self,
        hidden_states: Tensor,
        cu_seqlens: Tensor,
        position_ids: Tensor | None = None,
    ) -> Tensor:
        """Runs packed causal attention.

        Args:
            hidden_states: ``[total_tokens, hidden_size]`` packed token stream.
            cu_seqlens: ``[num_samples + 1]`` cumulative boundaries.
            position_ids: Optional ``[total_tokens]`` explicit positions
                (e.g. extremely large indices). Defaults to per-sample
                positions resetting to 0 at each boundary.

        Returns:
            ``[total_tokens, hidden_size]`` with identical token ordering.
        """
        if hidden_states.dim() != 2 or hidden_states.shape[1] != self.hidden_size:
            raise ValueError(
                f"hidden_states must be [total_tokens, {self.hidden_size}], "
                f"got {tuple(hidden_states.shape)}"
            )
        total = hidden_states.shape[0]
        cu_seqlens = torch.as_tensor(cu_seqlens, device=hidden_states.device)
        validate_cu_seqlens(cu_seqlens, total)

        q = self.q_proj(hidden_states).view(total, self.num_heads, self.head_dim)
        k = self.k_proj(hidden_states).view(total, self.num_kv_heads, self.head_dim)
        v = self.v_proj(hidden_states).view(total, self.num_kv_heads, self.head_dim)

        if position_ids is None:
            position_ids = position_ids_from_cu_seqlens(cu_seqlens)
        else:
            position_ids = torch.as_tensor(
                position_ids, device=hidden_states.device
            ).reshape(-1)
            if position_ids.numel() != total:
                raise ValueError(
                    f"position_ids must have {total} elements, got {position_ids.numel()}"
                )
        cos, sin = self.rotary(position_ids)
        q = apply_rotary_pos_emb(q, cos, sin)
        k = apply_rotary_pos_emb(k, cos, sin)

        out = packed_causal_attention(q, k, v, cu_seqlens)
        return self.o_proj(out.reshape(total, self.num_heads * self.head_dim))
