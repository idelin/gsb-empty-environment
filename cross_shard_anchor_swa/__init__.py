"""Cross-shard anchor sliding-window causal attention (pure CPU PyTorch).

Public entry points
------------------
* :func:`cross_shard_anchor_sliding_window_attention` -- functional core that
  shards a global ``(B, H, S, D)`` (or common layouts) sequence and runs the
  bounded-memory block-tiled kernel per shard.
* :class:`CrossShardAnchorSlidingWindowAttention` -- ``nn.Module`` wrapper with
  the same semantics and optional COO attention-weight export.
* :class:`AnchorSlidingWindowAttention` -- drop-in attention layer with Q/K/V/O
  projections, so projection-weight and input gradients are covered end to end.
* :func:`whole_sequence_anchor_sliding_window_attention` -- single-machine full
  sequence oracle used by the verification suite (it intentionally materialises
  the full ``S x S`` mask and is never used by the sharded kernel).

The sharded path never allocates an ``S x S`` attention matrix: each shard only
visits anchor blocks plus its sliding-window key span through fixed-size query
and key tiles with online softmax accumulation.
"""

from .geometry import (
    ShardPlan,
    anchor_sliding_window_mask,
    attention_allowed,
    iter_global_key_tiles,
    merge_intervals,
    qblock_key_segments,
    resolve_shard_bounds,
)
from .kernel import COOAttentionWeights, collect_coo_weights, tiled_shard_attention
from .module import AnchorSlidingWindowAttention, CrossShardAnchorSlidingWindowAttention
from .functional import (
    cross_shard_anchor_sliding_window_attention,
    cross_shard_attention_from_shards,
    cross_shard_anchor_sliding_window_weights,
)
from .reference import (
    whole_sequence_anchor_sliding_window_attention,
    whole_sequence_attention_weights,
)
from .store import ShardKVStore, split_sequence_into_shards

__version__ = "0.1.0"

# Convenience aliases for common naming conventions.
attention = cross_shard_anchor_sliding_window_attention
shard_anchor_sliding_window_attention = cross_shard_anchor_sliding_window_attention
CrossShardAnchorSWA = CrossShardAnchorSlidingWindowAttention

__all__ = [
    "attention",
    "AnchorSlidingWindowAttention",
    "COOAttentionWeights",
    "CrossShardAnchorSWA",
    "CrossShardAnchorSlidingWindowAttention",
    "ShardKVStore",
    "ShardPlan",
    "anchor_sliding_window_mask",
    "attention_allowed",
    "collect_coo_weights",
    "cross_shard_anchor_sliding_window_attention",
    "cross_shard_anchor_sliding_window_weights",
    "cross_shard_attention_from_shards",
    "iter_global_key_tiles",
    "merge_intervals",
    "qblock_key_segments",
    "resolve_shard_bounds",
    "shard_anchor_sliding_window_attention",
    "split_sequence_into_shards",
    "tiled_shard_attention",
    "whole_sequence_anchor_sliding_window_attention",
    "whole_sequence_attention_weights",
]
