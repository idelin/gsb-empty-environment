"""Graph partitioning and edge ownership for the distributed simulation.

Node ownership
--------------
Each node belongs to exactly one :class:`GraphPartition`. Two deterministic
strategies are provided:

``community``
    Nodes sharing a community label stay together (``label % num_parts``).
    This produces the realistic "community cut" where hub nodes have edges
    fanning out into many remote partitions.
``round_robin``
    Nodes are interleaved ``node_id % num_parts``, stressing maximal halo
    overlap. Empty partitions are trivially reproducible when there are fewer
    nodes than partitions.

Edge ownership
--------------
Every edge is assigned to the partition that owns its **destination** node.
Because node ownership is a partition, each edge lands in exactly one shard,
so gradients on edge features can never be double counted. A shard still needs
the features of remote source nodes (the halo) to aggregate its owned edges.
"""

from __future__ import annotations

from dataclasses import dataclass

import torch

from .graph import WeightedDiGraph


@dataclass
class GraphPartition:
    """A single shard: owned nodes, owned edges and precomputed halo needs."""

    part_id: int
    owned_nodes: torch.Tensor  # long, sorted unique node ids
    owned_edge_ids: torch.Tensor  # long, edge ids whose dst is owned
    halo_nodes: torch.Tensor  # long, sorted unique remote source node ids

    @property
    def is_empty(self) -> bool:
        return self.owned_nodes.numel() == 0


def node_ownership(
    num_nodes: int,
    num_parts: int,
    strategy: str = "community",
    community_labels: torch.Tensor | None = None,
) -> torch.Tensor:
    """Return a ``[num_nodes]`` tensor mapping node id -> partition id."""
    if num_parts < 1:
        raise ValueError("num_parts must be >= 1")
    node_ids = torch.arange(num_nodes, dtype=torch.long)
    if strategy == "round_robin":
        return node_ids % num_parts
    if strategy == "community":
        if community_labels is None:
            community_labels = node_ids
        labels = torch.as_tensor(community_labels, dtype=torch.long)
        if labels.shape[0] != num_nodes:
            raise ValueError("community_labels must cover every node")
        return labels % num_parts
    raise ValueError(f"unknown partition strategy: {strategy!r}")


def partition_graph(
    graph: WeightedDiGraph,
    num_parts: int,
    strategy: str = "community",
    community_labels: torch.Tensor | None = None,
) -> list[GraphPartition]:
    """Cut ``graph`` into ``num_parts`` :class:`GraphPartition` shards."""
    if not 2 <= num_parts <= 8:
        raise ValueError("acceptance range is 2..8 partitions")
    owner = node_ownership(
        graph.num_nodes, num_parts, strategy, community_labels
    )
    partitions: list[GraphPartition] = []
    for part_id in range(num_parts):
        owned_nodes = torch.nonzero(owner == part_id, as_tuple=False).squeeze(1)
        owned_mask = owner[graph.dst] == part_id
        owned_edge_ids = torch.nonzero(owned_mask, as_tuple=False).squeeze(1)

        if owned_edge_ids.numel():
            remote_src = graph.src[owned_edge_ids]
            remote_mask = owner[remote_src] != part_id
            halo_nodes = torch.unique(remote_src[remote_mask], sorted=True)
        else:
            halo_nodes = torch.empty(0, dtype=torch.long)

        partitions.append(
            GraphPartition(
                part_id=part_id,
                owned_nodes=owned_nodes,
                owned_edge_ids=owned_edge_ids,
                halo_nodes=halo_nodes,
            )
        )
    return partitions
