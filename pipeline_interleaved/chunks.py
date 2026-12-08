"""Model chunk partitioning for interleaved pipeline parallelism.

A sequential reference network ``nn.Sequential(layer_0, ..., layer_{L-1})`` is
partitioned into ``S = P * V`` ordered :class:`ModelChunk` modules.  Global
chunk ``c`` is placed on rank ``c % P`` as local virtual stage ``c // P``.
Chunks on the same rank are distinct ``nn.Module`` objects with distinct
parameters, exactly mirroring Megatron-style interleaved model parallelism.

The chunking is balanced: layer counts differ by at most one, and the ordered
concatenation of all chunks is functionally identical to the reference network.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import List, Sequence

import torch.nn as nn


@dataclass
class ModelChunk:
    """One global model chunk together with its placement metadata."""

    chunk_id: int
    rank: int
    virtual: int
    module: nn.Module

    def __call__(self, x):
        return self.module(x)


def _split_balanced(num_items: int, num_parts: int) -> List[int]:
    """Return ``num_parts`` contiguous, near-equal sizes summing to num_items."""
    base = num_items // num_parts
    extra = num_items % num_parts
    sizes = [base + (1 if i < extra else 0) for i in range(num_parts)]
    assert sum(sizes) == num_items
    return sizes


def build_interleaved_chunks(
    layers: Sequence[nn.Module],
    num_stages: int,
    num_virtual_stages: int,
) -> List[ModelChunk]:
    """Partition ``layers`` into ``P*V`` chunks placed across ranks.

    Args:
        layers: Ordered layer modules forming the full sequential network.
        num_stages: Number of physical pipeline ranks ``P``.
        num_virtual_stages: Number of virtual chunks per rank ``V``.

    Returns:
        A list of :class:`ModelChunk` ordered by global chunk id.  Chunk ``c``
        is hosted on rank ``c % P``.
    """
    if num_stages < 1 or num_virtual_stages < 1:
        raise ValueError("stage counts must be positive")
    num_chunks = num_stages * num_virtual_stages
    if len(layers) < num_chunks:
        raise ValueError(
            f"need at least {num_chunks} layers for P={num_stages}, V="
            f"{num_virtual_stages}, got {len(layers)}"
        )

    sizes = _split_balanced(len(layers), num_chunks)
    chunks: List[ModelChunk] = []
    start = 0
    for chunk_id, size in enumerate(sizes):
        block = nn.Sequential(*[layers[i] for i in range(start, start + size)])
        start += size
        chunks.append(
            ModelChunk(
                chunk_id=chunk_id,
                rank=chunk_id % num_stages,
                virtual=chunk_id // num_stages,
                module=block,
            )
        )
    return chunks


def chunks_for_rank(chunks: Sequence[ModelChunk], rank: int) -> List[ModelChunk]:
    """Return the ``V`` chunks owned by ``rank`` in increasing global order."""
    return [chunk for chunk in chunks if chunk.rank == rank]
