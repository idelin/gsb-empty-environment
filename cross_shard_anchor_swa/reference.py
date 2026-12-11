"""Single-machine whole-sequence reference oracle (verification only).

This deliberately materialises the dense ``(S, S)`` mask and attention matrix;
it is the equivalence baseline required by the task and must never be used by
the cross-shard production path.
"""

from __future__ import annotations

from typing import Optional, Tuple, Union

import torch

from .geometry import anchor_sliding_window_mask
from .layout_utils import normalize_bhsd, normalize_valid_mask


def whole_sequence_anchor_sliding_window_attention(
    query: torch.Tensor,
    key: torch.Tensor,
    value: torch.Tensor,
    anchor_len: int,
    window: int,
    *,
    scale: Optional[float] = None,
    layout: str = "BHSD",
    valid_mask: Optional[torch.Tensor] = None,
    return_weights: bool = False,
) -> Union[torch.Tensor, Tuple[torch.Tensor, torch.Tensor]]:
    """Dense full-sequence anchor sliding-window causal attention reference."""
    q, k, v, restore = normalize_bhsd(query, key, value, layout)
    batch, heads, seq_len, head_dim = q.shape
    if scale is None:
        scale = float(head_dim) ** -0.5

    allowed = anchor_sliding_window_mask(
        seq_len, anchor_len, window, device=q.device
    ).view(1, 1, seq_len, seq_len)
    mask = normalize_valid_mask(valid_mask, batch, seq_len, q.device)
    if mask is not None:
        allowed = allowed & mask.view(batch, 1, 1, seq_len)

    scores = torch.matmul(q, k.transpose(-1, -2)) * scale
    weights = torch.softmax(scores.masked_fill(~allowed, float("-inf")), dim=-1)
    output = torch.matmul(weights, v)
    output = restore(output)

    if return_weights:
        return output, weights
    return output


def whole_sequence_attention_weights(
    query: torch.Tensor,
    key: torch.Tensor,
    anchor_len: int,
    window: int,
    *,
    scale: Optional[float] = None,
    layout: str = "BHSD",
    valid_mask: Optional[torch.Tensor] = None,
) -> torch.Tensor:
    """Return the dense ``(B, H, S, S)`` reference attention weights."""
    q, k, _, _ = normalize_bhsd(query, key, key, layout)
    batch, heads, seq_len, head_dim = q.shape
    if scale is None:
        scale = float(head_dim) ** -0.5
    allowed = anchor_sliding_window_mask(
        seq_len, anchor_len, window, device=q.device
    ).view(1, 1, seq_len, seq_len)
    mask = normalize_valid_mask(valid_mask, batch, seq_len, q.device)
    if mask is not None:
        allowed = allowed & mask.view(batch, 1, 1, seq_len)
    scores = torch.matmul(q, k.transpose(-1, -2)) * scale
    return torch.softmax(scores.masked_fill(~allowed, float("-inf")), dim=-1)
