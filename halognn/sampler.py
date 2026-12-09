"""Deterministic multi-hop neighbor sampling.

The same routine drives both the single-replica reference and every shard:
the sampled incoming edges for a destination node depend only on
``(base_seed, hop, node_id)``, never on which partition processes the node or
on dictionary/process iteration order. A shard that reaches a remote node
through the halo therefore draws exactly the edges that the full-graph
reference would draw for that node, which is a prerequisite for 1e-5 forward
and backward agreement.
"""

from __future__ import annotations

from dataclasses import dataclass, field

import torch

# 63-bit mask keeps derived seeds inside the signed int64 range accepted by
# torch.Generator.manual_seed on every platform.
_SEED_MASK = (1 << 63) - 1
_HOP_STRIDE = 1_000_003
_NODE_STRIDE = 7_919


def _rng_for(base_seed: int, hop: int, node_id: int) -> torch.Generator:
    derived = (
        int(base_seed) + hop * _HOP_STRIDE + node_id * _NODE_STRIDE
    ) & _SEED_MASK
    generator = torch.Generator(device="cpu")
    generator.manual_seed(derived)
    return generator


@dataclass
class SampledSubgraph:
    """Edges selected at each hop and the closed node set they touch."""

    hop_edge_ids: list[torch.Tensor] = field(default_factory=list)
    node_ids: torch.Tensor = field(
        default_factory=lambda: torch.empty(0, dtype=torch.long)
    )

    @property
    def num_hops(self) -> int:
        return len(self.hop_edge_ids)

    def all_edge_ids(self) -> torch.Tensor:
        if not self.hop_edge_ids:
            return torch.empty(0, dtype=torch.long)
        return torch.unique(torch.cat(self.hop_edge_ids), sorted=True)


def sample_edges_into(
    dst_nodes: torch.Tensor,
    incoming_adjacency: list[torch.Tensor],
    fanout: int,
    hop: int,
    base_seed: int,
) -> torch.Tensor:
    """Deterministically select up to ``fanout`` incoming edges per destination.

    Nodes with ``<= fanout`` incoming edges keep all of them (parallel edges
    and self-loops included). Nodes with more edges draw ``fanout`` of them
    without replacement using a per-node seeded generator. Selected edge ids
    are returned in globally sorted order, giving a canonical aggregation order
    on every shard.
    """
    if fanout <= 0:
        raise ValueError("fanout must be positive")
    selected: list[torch.Tensor] = []
    for node_id in torch.unique(dst_nodes, sorted=True).tolist():
        edge_ids = incoming_adjacency[node_id]
        if edge_ids.numel() == 0:
            # Isolated zero-in-degree node: contributes no messages; the
            # message-passing layer keeps its own feature via a zero-safe norm.
            continue
        if edge_ids.numel() <= fanout:
            chosen = edge_ids
        else:
            generator = _rng_for(base_seed, hop, node_id)
            permutation = torch.randperm(edge_ids.numel(), generator=generator)
            chosen = edge_ids[permutation[:fanout]]
            chosen, _ = torch.sort(chosen)
        selected.append(chosen)
    if not selected:
        return torch.empty(0, dtype=torch.long)
    return torch.unique(torch.cat(selected), sorted=True)


def expand_frontier(edge_ids: torch.Tensor, src: torch.Tensor) -> torch.Tensor:
    """Return the unique source nodes of a selected edge set."""
    if edge_ids.numel() == 0:
        return torch.empty(0, dtype=torch.long)
    return torch.unique(src[edge_ids], sorted=True)


def multi_hop_sample(
    seed_nodes: torch.Tensor,
    graph,
    fanouts: list[int],
    base_seed: int,
) -> SampledSubgraph:
    """Sample a ``len(fanouts)``-hop inward neighborhood from ``seed_nodes``.

    Hop ``k`` expands the frontier reached at hop ``k-1`` (the seed set for the
    first hop). Every reached node, including seeds and isolated nodes, is
    recorded in ``node_ids`` so feature lookup never misses a row. The routine
    is purely a function of ``(base_seed, fanouts, graph)`` and therefore
    returns identical edge ids in the reference and in any partition layout.
    """
    adjacency = graph.incoming_adjacency()
    frontier = torch.unique(seed_nodes.long(), sorted=True)
    hop_edge_ids: list[torch.Tensor] = []
    touched = [frontier]
    for hop, fanout in enumerate(fanouts):
        edge_ids = sample_edges_into(frontier, adjacency, fanout, hop, base_seed)
        hop_edge_ids.append(edge_ids)
        frontier = expand_frontier(edge_ids, graph.src)
        touched.append(frontier)
    non_empty = [tensor for tensor in touched if tensor.numel()]
    node_ids = (
        torch.unique(torch.cat(non_empty), sorted=True)
        if non_empty
        else torch.empty(0, dtype=torch.long)
    )
    return SampledSubgraph(hop_edge_ids, node_ids)
