"""Packed (sequence-packing) attention and rotary position embedding modules.

This package provides CPU-friendly building blocks for long-context
fine-tuning engines that concatenate multiple variable-length samples into a
single compact 1-D token stream:

- :class:`PackedCausalSelfAttention` runs causal self-attention per packed
  sample, described only by cumulative sequence lengths (``cu_seqlens``),
  without ever materializing a full ``total_tokens x total_tokens`` mask.
- :class:`RotaryEmbedding` / :func:`apply_rotary_pos_emb` implement RoPE with
  per-sample position reset driven by explicit ``position_ids``.
- Helpers :func:`cu_seqlens_from_seqlens` and
  :func:`position_ids_from_cu_seqlens` build the boundary descriptors.

All operations support autograd, so first-order input gradients flow back
through the packed stream exactly as if every sample had been executed
independently.
"""

from .attention import (
    PackedCausalSelfAttention,
    cu_seqlens_from_seqlens,
    packed_causal_attention,
    validate_cu_seqlens,
)
from .rope import (
    RotaryEmbedding,
    apply_rotary_pos_emb,
    position_ids_from_cu_seqlens,
    rotate_half,
)

__all__ = [
    "PackedCausalSelfAttention",
    "RotaryEmbedding",
    "apply_rotary_pos_emb",
    "cu_seqlens_from_seqlens",
    "packed_causal_attention",
    "position_ids_from_cu_seqlens",
    "rotate_half",
    "validate_cu_seqlens",
]

__version__ = "0.1.0"
