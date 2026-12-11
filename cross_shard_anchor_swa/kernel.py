"""Block-tiled, memory-bounded attention kernel for one sequence shard.

The kernel is a differentiable online-softmax (Flash-style) recurrence over
fixed-size query blocks and key tiles.  Peak live tensor memory is proportional
to ``q_block * kv_block`` score tiles plus ``q_block * head_dim`` accumulators;
it never materialises the shard-by-window score matrix, let alone an ``S x S``
matrix.  All operations are ordinary differentiable PyTorch ops, so autograd
produces Q/K/V gradients through the exact tiled computation.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Callable, Dict, List, Optional, Tuple

import torch

from .geometry import (
    attention_allowed,
    iter_global_key_tiles,
    qblock_key_segments,
)
from .store import ShardKVStore

TileObserver = Callable[[Dict[str, object]], None]


@dataclass
class COOAttentionWeights:
    """Sparse (COO) attention weights over all allowed query/key pairs.

    ``indices`` has shape ``(4, nnz)`` with rows ``(batch, head, query_global,
    key_global)`` and ``values`` has shape ``(nnz,)``.  The dense logical shape
    is ``(B, H, S, S)`` but only the anchor/window allowed pairs are stored.
    """

    indices: torch.Tensor
    values: torch.Tensor
    shape: Tuple[int, int, int, int]

    @property
    def num_pairs(self) -> int:
        return int(self.indices.shape[1])

    def to_sparse_coo(self) -> torch.Tensor:
        return torch.sparse_coo_tensor(
            self.indices, self.values, size=self.shape, device=self.indices.device
        ).coalesce()

    def to_dense(self) -> torch.Tensor:
        return self.to_sparse_coo().to_dense()


def _score_tile(
    query_block: torch.Tensor,
    key_tile: torch.Tensor,
    query_pos: torch.Tensor,
    key_pos: torch.Tensor,
    anchor_len: int,
    window: int,
    scale: float,
    negative_fill: float,
    valid_mask: Optional[torch.Tensor],
) -> torch.Tensor:
    scores = torch.matmul(query_block, key_tile.transpose(-1, -2)) * scale
    allowed = attention_allowed(
        query_pos.view(1, 1, -1, 1),
        key_pos.view(1, 1, 1, -1),
        anchor_len,
        window,
    )
    if valid_mask is not None:
        key_valid = valid_mask.index_select(1, key_pos)
        allowed = allowed & key_valid.view(key_valid.shape[0], 1, 1, -1)
    return scores.masked_fill(~allowed, negative_fill)


def tiled_shard_attention(
    query_shard: torch.Tensor,
    store: ShardKVStore,
    bound: Tuple[int, int],
    *,
    seq_len: int,
    anchor_len: int,
    window: int,
    scale: float,
    q_block: int = 64,
    kv_block: int = 128,
    valid_mask: Optional[torch.Tensor] = None,
    shard_index: int = 0,
    tile_observer: Optional[TileObserver] = None,
) -> torch.Tensor:
    """Compute attention outputs for one shard's queries.

    Args:
        query_shard: ``(B, H, L, D)`` local query tensor (a view is fine).
        store: serves K/V tiles for global key ranges.
        bound: global ``(start, end)`` positions of this shard.
        seq_len: total global sequence length ``S``.
        q_block/kv_block: tile sizes that cap peak memory.
        valid_mask: optional normalized ``(B, S)`` real-token mask.
        tile_observer: optional callback receiving per-tile shape diagnostics.

    Returns:
        ``(B, H, L, D)`` attention output for the shard.
    """
    shard_start, shard_end = int(bound[0]), int(bound[1])
    batch, heads, length, head_dim = query_shard.shape
    if length != shard_end - shard_start:
        raise ValueError(
            f"query shard length {length} does not match bound {bound}"
        )
    if int(anchor_len) < 0 or int(window) < 1:
        raise ValueError("anchor_len must be >= 0 and window must be >= 1")

    q_tile = max(1, int(q_block))
    k_tile = max(1, int(kv_block))
    dtype = query_shard.dtype
    negative_fill = float(torch.finfo(dtype).min)
    device = query_shard.device

    output_blocks: List[torch.Tensor] = []

    for local_q0 in range(0, length, q_tile):
        local_q1 = min(length, local_q0 + q_tile)
        global_q0 = shard_start + local_q0
        global_q1 = shard_start + local_q1
        block_rows = local_q1 - local_q0

        query_block = query_shard[:, :, local_q0:local_q1, :]
        query_pos = torch.arange(global_q0, global_q1, device=device, dtype=torch.long)
        segments = qblock_key_segments(
            global_q0, global_q1, anchor_len, seq_len, window
        )

        running_max = torch.full(
            (batch, heads, block_rows), negative_fill, device=device, dtype=dtype
        )
        running_sum = torch.zeros(
            (batch, heads, block_rows), device=device, dtype=dtype
        )
        running_output = torch.zeros(
            (batch, heads, block_rows, head_dim), device=device, dtype=dtype
        )

        for tile_start, tile_end in iter_global_key_tiles(
            segments, store.bounds, k_tile
        ):
            tile = store.tile(tile_start, tile_end)
            scores = _score_tile(
                query_block,
                tile.key,
                query_pos,
                tile.positions,
                anchor_len,
                window,
                scale,
                negative_fill,
                valid_mask,
            )
            if tile_observer is not None:
                tile_observer(
                    {
                        "shard": shard_index,
                        "q_global_start": global_q0,
                        "q_rows": block_rows,
                        "key_cols": tile_end - tile_start,
                        "score_shape": tuple(scores.shape),
                        "max_score_per_head": int(block_rows * (tile_end - tile_start)),
                    }
                )

            tile_max = scores.amax(dim=-1)
            new_max = torch.maximum(running_max, tile_max)
            rescale = torch.exp(running_max - new_max)
            probabilities = torch.exp(scores - new_max.unsqueeze(-1))

            running_sum = rescale * running_sum + probabilities.sum(dim=-1)
            running_output = (
                rescale.unsqueeze(-1) * running_output
                + torch.matmul(probabilities, tile.value)
            )
            running_max = new_max

        output_blocks.append(running_output / running_sum.unsqueeze(-1))

    return torch.cat(output_blocks, dim=2)


def collect_coo_weights(
    query_shards: Sequence[torch.Tensor],
    store: ShardKVStore,
    bounds: Sequence[Tuple[int, int]],
    *,
    seq_len: int,
    anchor_len: int,
    window: int,
    scale: float,
    q_block: int = 64,
    kv_block: int = 128,
    valid_mask: Optional[torch.Tensor] = None,
) -> COOAttentionWeights:
    """Export allowed attention weights as COO triples via bounded q-blocks.

    Each q-block gathers only its anchor/window key union (at most
    ``anchor_len + window + q_block`` columns) and runs one standard softmax,
    so this helper never builds an ``S x S`` dense matrix either.
    """
    batch, heads = query_shards[0].shape[:2]
    q_tile = max(1, int(q_block))
    k_tile = max(1, int(kv_block))
    dtype = query_shards[0].dtype
    negative_fill = float(torch.finfo(dtype).min)

    index_chunks: List[torch.Tensor] = []
    value_chunks: List[torch.Tensor] = []

    for shard_index, (shard_start, shard_end) in enumerate(bounds):
        length = shard_end - shard_start
        if length == 0:
            continue
        query_shard = query_shards[shard_index]

        for local_q0 in range(0, length, q_tile):
            local_q1 = min(length, local_q0 + q_tile)
            global_q0 = shard_start + local_q0
            global_q1 = shard_start + local_q1
            block_rows = local_q1 - local_q0
            query_block = query_shard[:, :, local_q0:local_q1, :]
            query_pos = torch.arange(
                global_q0, global_q1, device=query_shard.device, dtype=torch.long
            )

            segments = qblock_key_segments(
                global_q0, global_q1, anchor_len, seq_len, window
            )
            tiles = [
                store.tile(tile_start, tile_end)
                for tile_start, tile_end in iter_global_key_tiles(
                    segments, store.bounds, k_tile
                )
            ]
            key_plan = torch.cat([tile.key for tile in tiles], dim=2)
            key_positions = torch.cat([tile.positions for tile in tiles], dim=0)

            scores = torch.matmul(
                query_block, key_plan.transpose(-1, -2)
            ) * scale
            geometry_allowed = attention_allowed(
                query_pos.view(block_rows, 1),
                key_positions.view(1, -1),
                anchor_len,
                window,
            )
            if valid_mask is not None:
                key_valid = valid_mask[:, key_positions]
                allowed = geometry_allowed.unsqueeze(0) & key_valid.unsqueeze(1)
            else:
                allowed = geometry_allowed.unsqueeze(0).expand(
                    batch, block_rows, key_positions.numel()
                )

            weights = torch.softmax(
                scores.masked_fill(~allowed.unsqueeze(1), negative_fill), dim=-1
            )

            for batch_index in range(batch):
                allowed_rows = allowed[batch_index]
                nonzero = allowed_rows.nonzero(as_tuple=False)
                if nonzero.numel() == 0:
                    continue
                row_index = nonzero[:, 0]
                col_index = nonzero[:, 1]
                query_global = global_q0 + row_index
                key_global = key_positions[col_index]
                pair_count = nonzero.shape[0]
                for head_index in range(heads):
                    values = weights[batch_index, head_index, row_index, col_index]
                    indices = torch.stack(
                        [
                            torch.full(
                                (pair_count,),
                                batch_index,
                                dtype=torch.long,
                                device=query_shard.device,
                            ),
                            torch.full(
                                (pair_count,),
                                head_index,
                                dtype=torch.long,
                                device=query_shard.device,
                            ),
                            query_global,
                            key_global,
                        ],
                        dim=0,
                    )
                    index_chunks.append(indices)
                    value_chunks.append(values)

    if index_chunks:
        indices = torch.cat(index_chunks, dim=1)
        values = torch.cat(value_chunks, dim=0)
    else:
        indices = torch.empty((4, 0), dtype=torch.long)
        values = torch.empty((0,), dtype=dtype)

    return COOAttentionWeights(
        indices=indices, values=values, shape=(batch, heads, seq_len, seq_len)
    )
