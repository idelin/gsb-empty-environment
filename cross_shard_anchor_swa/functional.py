"""Functional entry points for cross-shard anchor sliding-window attention."""

from __future__ import annotations

from typing import List, Optional, Sequence, Tuple, Union

import torch

from .geometry import resolve_shard_bounds
from .kernel import COOAttentionWeights, collect_coo_weights, tiled_shard_attention
from .layout_utils import normalize_bhsd, normalize_valid_mask
from .store import ShardKVStore, split_sequence_into_shards

TensorOrShards = Union[torch.Tensor, Sequence[torch.Tensor]]


def _promote_dtype(tensor: torch.Tensor) -> Tuple[torch.Tensor, torch.dtype]:
    original = tensor.dtype
    if original in (torch.float16, torch.bfloat16):
        return tensor.to(torch.float32), original
    return tensor, original


def cross_shard_attention_from_shards(
    query_shards: Sequence[torch.Tensor],
    key_shards: Sequence[torch.Tensor],
    value_shards: Sequence[torch.Tensor],
    bounds: Sequence[Tuple[int, int]],
    *,
    anchor_len: int,
    window: int,
    scale: Optional[float] = None,
    q_block: int = 64,
    kv_block: int = 128,
    valid_mask: Optional[torch.Tensor] = None,
    tile_observer=None,
) -> List[torch.Tensor]:
    """Run the bounded kernel independently on each sequence shard.

    Each shard tensor uses internal ``(B, H, L_r, D)`` layout.  K/V tiles for
    window ranges owned by neighbouring shards are served as differentiable
    views by :class:`ShardKVStore`.  Returns one output tensor per shard (empty
    shards produce ``(B, H, 0, D)`` outputs).
    """
    if len(query_shards) != len(key_shards) or len(query_shards) != len(value_shards):
        raise ValueError("query/key/value shard lists must have equal length")
    if len(query_shards) != len(bounds):
        raise ValueError("shard lists and bounds must have equal length")
    if not query_shards:
        raise ValueError("at least one shard is required")

    batch, heads, _, head_dim = query_shards[0].shape
    device = query_shards[0].device
    seq_len = int(bounds[-1][1])
    if scale is None:
        scale = float(head_dim) ** -0.5
    mask = normalize_valid_mask(valid_mask, batch, seq_len, device)
    store = ShardKVStore(key_shards, value_shards, tuple(bounds), seq_dim=2)

    outputs: List[torch.Tensor] = []
    for shard_index, bound in enumerate(bounds):
        shard_start, shard_end = int(bound[0]), int(bound[1])
        if shard_end == shard_start:
            outputs.append(
                query_shards[shard_index].new_empty((batch, heads, 0, head_dim))
            )
            continue
        outputs.append(
            tiled_shard_attention(
                query_shards[shard_index],
                store,
                (shard_start, shard_end),
                seq_len=seq_len,
                anchor_len=anchor_len,
                window=window,
                scale=scale,
                q_block=q_block,
                kv_block=kv_block,
                valid_mask=mask,
                shard_index=shard_index,
                tile_observer=tile_observer,
            )
        )
    return outputs


def cross_shard_anchor_sliding_window_attention(
    query: TensorOrShards,
    key: TensorOrShards,
    value: TensorOrShards,
    anchor_len: int,
    window: int,
    *,
    shard_sizes: Optional[Sequence[int]] = None,
    num_shards: Optional[int] = None,
    shard_size: Optional[int] = None,
    scale: Optional[float] = None,
    q_block: int = 64,
    kv_block: int = 128,
    layout: str = "BHSD",
    valid_mask: Optional[torch.Tensor] = None,
    return_attention_weights: bool = False,
    tile_observer=None,
) -> Union[torch.Tensor, Tuple[torch.Tensor, COOAttentionWeights]]:
    """Cross-shard anchor sliding-window causal attention.

    The primary call accepts global Q/K/V in one of the supported layouts (see
    :func:`cross_shard_anchor_swa.layout_utils.normalize_bhsd`) and a sharding
    specification.  It splits the sequence into shard views, runs the tiled
    kernel per shard, and concatenates the outputs in global order.

    Alternatively Q/K/V may be lists/tuples of per-shard ``(B, H, L_r, D)``
    tensors; their lengths define the bounds and ``shard_*`` arguments are
    ignored.

    The computation is differentiable with respect to every Q/K/V tensor (and,
    through a projection layer, to projection weights and inputs).  No full
    ``S x S`` attention matrix is allocated on the sharded path.
    """
    if isinstance(query, (list, tuple)):
        q_shards = tuple(query)
        k_shards = tuple(key)  # type: ignore[arg-type]
        v_shards = tuple(value)  # type: ignore[arg-type]
        sizes = [int(tensor.shape[2]) for tensor in q_shards]
        bounds: List[Tuple[int, int]] = []
        cursor = 0
        for size in sizes:
            bounds.append((cursor, cursor + size))
            cursor += size
        seq_len = cursor
        batch, heads, _, head_dim = q_shards[0].shape
        if scale is None:
            scale = float(head_dim) ** -0.5
        mask = normalize_valid_mask(valid_mask, batch, seq_len, q_shards[0].device)
        outputs = cross_shard_attention_from_shards(
            q_shards,
            k_shards,
            v_shards,
            bounds,
            anchor_len=anchor_len,
            window=window,
            scale=scale,
            q_block=q_block,
            kv_block=kv_block,
            valid_mask=mask,
            tile_observer=tile_observer,
        )
        output = torch.cat(outputs, dim=2)
        if return_attention_weights:
            store = ShardKVStore(k_shards, v_shards, tuple(bounds), seq_dim=2)
            weights = collect_coo_weights(
                q_shards,
                store,
                bounds,
                seq_len=seq_len,
                anchor_len=anchor_len,
                window=window,
                scale=scale,
                q_block=q_block,
                kv_block=kv_block,
                valid_mask=mask,
            )
            return output, weights
        return output

    q_norm, k_norm, v_norm, restore = normalize_bhsd(query, key, value, layout)
    q_compute, original_dtype = _promote_dtype(q_norm)
    k_compute, _ = _promote_dtype(k_norm)
    v_compute, _ = _promote_dtype(v_norm)

    batch, heads, seq_len, head_dim = q_compute.shape
    if not (k_compute.shape == q_compute.shape and v_compute.shape == q_compute.shape):
        raise ValueError("Q/K/V must have identical shapes after layout normalization")
    if scale is None:
        scale = float(head_dim) ** -0.5

    plan = resolve_shard_bounds(
        seq_len,
        shard_sizes=shard_sizes,
        num_shards=num_shards,
        shard_size=shard_size,
    )
    mask = normalize_valid_mask(valid_mask, batch, seq_len, q_compute.device)

    q_shards = split_sequence_into_shards(q_compute, plan.bounds, seq_dim=2)
    k_shards = split_sequence_into_shards(k_compute, plan.bounds, seq_dim=2)
    v_shards = split_sequence_into_shards(v_compute, plan.bounds, seq_dim=2)

    output_shards = cross_shard_attention_from_shards(
        q_shards,
        k_shards,
        v_shards,
        plan.bounds,
        anchor_len=anchor_len,
        window=window,
        scale=scale,
        q_block=q_block,
        kv_block=kv_block,
        valid_mask=mask,
        tile_observer=tile_observer,
    )
    output = torch.cat(output_shards, dim=2)
    output = output.to(original_dtype)
    output = restore(output)

    if return_attention_weights:
        store = ShardKVStore(k_shards, v_shards, plan.bounds, seq_dim=2)
        weights = collect_coo_weights(
            q_shards,
            store,
            plan.bounds,
            seq_len=seq_len,
            anchor_len=anchor_len,
            window=window,
            scale=scale,
            q_block=q_block,
            kv_block=kv_block,
            valid_mask=mask,
        )
        return output, weights
    return output


def cross_shard_anchor_sliding_window_weights(
    query: torch.Tensor,
    key: torch.Tensor,
    value: torch.Tensor,
    anchor_len: int,
    window: int,
    *,
    shard_sizes: Optional[Sequence[int]] = None,
    num_shards: Optional[int] = None,
    shard_size: Optional[int] = None,
    scale: Optional[float] = None,
    q_block: int = 64,
    kv_block: int = 128,
    layout: str = "BHSD",
    valid_mask: Optional[torch.Tensor] = None,
) -> COOAttentionWeights:
    """Convenience wrapper returning only the sparse allowed-pair weights."""
    _, weights = cross_shard_anchor_sliding_window_attention(
        query,
        key,
        value,
        anchor_len,
        window,
        shard_sizes=shard_sizes,
        num_shards=num_shards,
        shard_size=shard_size,
        scale=scale,
        q_block=q_block,
        kv_block=kv_block,
        layout=layout,
        valid_mask=valid_mask,
        return_attention_weights=True,
    )
    return weights
