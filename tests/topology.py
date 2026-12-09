"""Deterministic extreme-topology graph factory used by the acceptance tests.

The generated directed weighted multigraph deliberately packs every failure
mode from the specification into one reproducible instance:

* isolated zero-degree nodes;
* multiple parallel directed edges between the same ordered pair;
* self-loop edges;
* a high-degree hub whose edges fan out across every partition;
* dense community blocks so community cutting produces heavy boundary overlap;
* enough nodes to leave an empty partition at high shard counts.
"""

from __future__ import annotations

import torch

from halognn.graph import WeightedDiGraph


def build_extreme_graph(
    num_nodes: int = 64,
    feature_dim: int = 8,
    seed: int = 2026,
    dtype: torch.dtype = torch.float64,
) -> tuple[WeightedDiGraph, torch.Tensor, torch.Tensor]:
    """Return ``(graph, node_features, edge_weight)`` for an extreme topology."""
    generator = torch.Generator(device="cpu").manual_seed(seed)
    src: list[int] = []
    dst: list[int] = []

    # Community blocks create realistic community cuts with boundary edges.
    block = max(4, num_nodes // 6)
    for block_start in range(0, num_nodes - block + 1, block):
        members = list(range(block_start, min(block_start + block, num_nodes)))
        for left in members:
            for right in members:
                if left != right and int(torch.randint(3, (1,), generator=generator)):
                    src.append(left)
                    dst.append(right)

    # Hub: node 0 has edges to/from almost every node across all partitions.
    hub = 0
    for node_id in range(1, num_nodes - 3):
        if int(torch.randint(2, (1,), generator=generator)):
            src.extend([hub, node_id])
            dst.extend([node_id, hub])

    # Explicit parallel directed edges (three copies on one ordered pair) and
    # explicit self-loops. Self-loop ids stay in the low range so the trailing
    # isolated nodes remain isolated even for the tiny 5-node stress graph.
    src.extend([1, 1, 1])
    dst.extend([2, 2, 2])
    self_loop_ids = [node for node in (3, 4) if node < num_nodes - 3]
    if hub < num_nodes - 3:
        self_loop_ids.append(hub)
    for node_id in self_loop_ids:
        src.append(node_id)
        dst.append(node_id)

    # Keep the last three nodes completely isolated (no edges at all).
    isolated = [num_nodes - 1, num_nodes - 2, num_nodes - 3]
    for node_id in isolated:
        assert node_id >= 0
        assert node_id not in src and node_id not in dst

    src_tensor = torch.tensor(src, dtype=torch.long)
    dst_tensor = torch.tensor(dst, dtype=torch.long)
    weight = torch.empty(src_tensor.numel(), dtype=dtype).uniform_(
        0.2, 2.5, generator=generator
    )
    node_features = torch.empty(
        num_nodes, feature_dim, dtype=dtype
    ).normal_(generator=generator)
    graph = WeightedDiGraph(
        src_tensor, dst_tensor, weight, num_nodes=num_nodes,
        node_features=node_features,
    )
    return graph, node_features, weight


def build_community_labels(num_nodes: int, num_communities: int) -> torch.Tensor:
    """Round-robined community labels compatible with ``label % num_parts``."""
    labels = torch.arange(num_nodes, dtype=torch.long) % num_communities
    return labels
