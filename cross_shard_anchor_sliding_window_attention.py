"""Top-level import shim for the cross-shard anchor sliding-window module.

The canonical implementation lives in the ``cross_shard_anchor_swa`` package;
this module re-exports its public API under the descriptive task name so that
``import cross_shard_anchor_sliding_window_attention`` works from the workspace
root.
"""

from cross_shard_anchor_swa import (
    COOAttentionWeights,
    AnchorSlidingWindowAttention,
    CrossShardAnchorSlidingWindowAttention,
    ShardKVStore,
    ShardPlan,
    anchor_sliding_window_mask,
    attention_allowed,
    collect_coo_weights,
    cross_shard_anchor_sliding_window_attention,
    cross_shard_anchor_sliding_window_weights,
    cross_shard_attention_from_shards,
    iter_global_key_tiles,
    merge_intervals,
    qblock_key_segments,
    resolve_shard_bounds,
    split_sequence_into_shards,
    tiled_shard_attention,
    whole_sequence_anchor_sliding_window_attention,
)

__all__ = [
    "COOAttentionWeights",
    "AnchorSlidingWindowAttention",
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
    "split_sequence_into_shards",
    "tiled_shard_attention",
    "whole_sequence_anchor_sliding_window_attention",
]
