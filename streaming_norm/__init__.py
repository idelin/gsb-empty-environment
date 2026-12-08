"""Streaming, unevenly-sharded LayerNorm and RMSNorm for CPU PyTorch.

The public API is intentionally small::

    from streaming_norm import streaming_layer_norm, streaming_rms_norm

    y = streaming_layer_norm(x, shard_sizes=[7, 13, 5], weight=w, bias=b)
    y = streaming_rms_norm(x, shard_sizes=[7, 13, 5], weight=w, bias=b)

Both functions accept a :class:`ShardedDim`, shard lengths, boundaries, or
half-open ranges, and preserve PyTorch autograd for inputs and affine
parameters.
"""

from ._functional import (
    chunked_layer_norm,
    chunked_rms_norm,
    layer_norm,
    rms_norm,
    sharded_layer_norm,
    sharded_rms_norm,
    streaming_layer_norm,
    streaming_layernorm,
    streaming_norm,
    streaming_rms_norm,
    streaming_rmsnorm,
)
from ._modules import (
    ChunkedLayerNorm,
    ChunkedRMSNorm,
    LayerNorm,
    RMSNorm,
    SequenceParallelNorm,
    ShardedLayerNorm,
    ShardedNorm,
    ShardedRMSNorm,
    StreamingLayerNorm,
    StreamingNormalization,
    StreamingNorm,
    StreamingRMSNorm,
)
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
    "StreamingNorm",
    "StreamingLayerNorm",
    "StreamingRMSNorm",
    "ChunkedLayerNorm",
    "ChunkedRMSNorm",
    "ShardedLayerNorm",
    "ShardedRMSNorm",
    "ShardedNorm",
    "SequenceParallelNorm",
    "StreamingNormalization",
    "LayerNorm",
    "RMSNorm",
]

__version__ = "0.1.0"
