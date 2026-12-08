"""ShardedDim helpers for :mod:`streaming_norm`."""

from ._sharded import (
    ShardedDim,
    as_sharded_dim,
    iter_ranges,
    normalize_shards,
)

__all__ = [
    "ShardedDim",
    "normalize_shards",
    "as_sharded_dim",
    "iter_ranges",
]
