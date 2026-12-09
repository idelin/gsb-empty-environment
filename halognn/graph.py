"""Directed weighted multigraph used by the partitioning pipeline.

The graph explicitly models the problematic topologies called out in the
specification:

* isolated zero-in-degree / zero-out-degree nodes;
* multiple parallel directed edges between the same ordered node pair;
* self-loop edges;
* high-degree hub nodes shared by many partitions after cutting.

Edges are stored in stable, sorted order so that sampling and message passing
are bit-for-bit deterministic across runs and across partition layouts.
"""

from __future__ import annotations

from dataclasses import dataclass

import torch


@dataclass
class EdgeIndex:
    """Compact edge list with parallel edges and self-loops allowed."""

    src: torch.Tensor  # long [num_edges]
    dst: torch.Tensor  # long [num_edges]
    weight: torch.Tensor  # floating [num_edges]

    def __post_init__(self) -> None:
        if self.src.dtype != torch.long:
            self.src = self.src.long()
        if self.dst.dtype != torch.long:
            self.dst = self.dst.long()
        if self.src.shape != self.dst.shape:
            raise ValueError("src and dst must have the same shape")
        if self.weight.shape[0] != self.src.shape[0]:
            raise ValueError("weight must have one entry per edge")

    @property
    def num_edges(self) -> int:
        return int(self.src.shape[0])

    def to(self, dtype: torch.dtype) -> "EdgeIndex":
        return EdgeIndex(self.src, self.dst, self.weight.to(dtype))


class WeightedDiGraph:
    """A directed, weighted multigraph with contiguous node ids ``0..N-1``.

    Parameters
    ----------
    src, dst:
        Endpoint arrays. Parallel edges and ``src == dst`` self-loops are
        legal.
    weight:
        Per-edge scalar weights, treated as differentiable edge features.
    num_nodes:
        Number of nodes. Defaults to ``max(endpoint) + 1`` but must be given
        explicitly when the graph contains trailing isolated nodes.
    node_features:
        Optional ``[num_nodes, feature_dim]`` differentiable node features.
    """

    def __init__(
        self,
        src: torch.Tensor,
        dst: torch.Tensor,
        weight: torch.Tensor,
        num_nodes: int | None = None,
        node_features: torch.Tensor | None = None,
    ) -> None:
        src = torch.as_tensor(src, dtype=torch.long)
        dst = torch.as_tensor(dst, dtype=torch.long)
        weight = torch.as_tensor(weight)
        if not weight.is_floating_point():
            weight = weight.to(torch.float64)
        if src.numel() != dst.numel() or src.numel() != weight.numel():
            raise ValueError("src, dst and weight must have equal length")
        if src.numel():
            max_endpoint = int(torch.max(torch.stack([src, dst])).item())
        else:
            max_endpoint = -1
        if num_nodes is None:
            num_nodes = max_endpoint + 1
        if num_nodes <= max_endpoint:
            raise ValueError("num_nodes is smaller than an observed endpoint")
        if node_features is not None and node_features.shape[0] != num_nodes:
            raise ValueError("node_features row count must equal num_nodes")

        order = torch.argsort(dst * num_nodes + src, stable=True)
        self._src = src[order].contiguous()
        self._dst = dst[order].contiguous()
        self._weight = weight[order].contiguous()
        self._num_nodes = int(num_nodes)
        self._node_features = node_features
        self._in_adj: list[torch.Tensor] | None = None

    @property
    def num_nodes(self) -> int:
        return self._num_nodes

    @property
    def num_edges(self) -> int:
        return int(self._src.shape[0])

    @property
    def edges(self) -> EdgeIndex:
        return EdgeIndex(self._src, self._dst, self._weight)

    @property
    def src(self) -> torch.Tensor:
        return self._src

    @property
    def dst(self) -> torch.Tensor:
        return self._dst

    @property
    def weight(self) -> torch.Tensor:
        return self._weight

    @property
    def node_features(self) -> torch.Tensor | None:
        return self._node_features

    def incoming_adjacency(self) -> list[torch.Tensor]:
        """Return per-destination edge-id lists, sorted for determinism."""
        if self._in_adj is not None:
            return self._in_adj
        adjacency: list[list[int]] = [[] for _ in range(self._num_nodes)]
        for edge_id, node_id in enumerate(self._dst.tolist()):
            adjacency[node_id].append(edge_id)
        self._in_adj = [torch.tensor(ids, dtype=torch.long) for ids in adjacency]
        return self._in_adj

    def incoming_weight_sum(self) -> torch.Tensor:
        """Global sum of incoming edge weights per node (the normalization).

        Computed once from the *whole* graph and shared as an immutable
        statistic with every partition. Using a per-partition local sum would
        double-count / drop boundary edges and shift hub embeddings; the
        returned tensor is detached by callers before normalization so the
        single-replica reference and every shard use identical denominators.
        """
        total = torch.zeros(self._num_nodes, dtype=self._weight.dtype)
        if self.num_edges:
            total.scatter_add_(0, self._dst, self._weight)
        return total
