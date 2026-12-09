"""Single-host simulation of the distributed partitioned training pipeline.

Two numerically equivalent entry points are provided:

:class:`FullGraphReference`
    One replica holds the whole graph, runs deterministic multi-hop sampling
    and the stacked message-passing layers, then back-propagates. This is the
    ground-truth embedding / gradient reference.

:class:`DistributedTrainer`
    Cuts the graph into shards, samples each shard deterministically, performs
    per-layer set-deduplicated halo exchange of boundary activations,
    aggregates only destination-owned edges (every edge processed once) and
    all-reduces the partial outputs with scatter ops before a single backward.

The distributed path uses the *same* global leaf tensors for node and edge
features as the reference. Halo fetches are differentiable slices of those
leaves / hidden tensors, and edge ownership is a partition, so backward
scatter-adds each edge and node contribution exactly once: no hub gradient is
double counted and no empty-partition gradient is lost.
"""

from __future__ import annotations

import time
from dataclasses import dataclass, field

import torch

from .graph import WeightedDiGraph
from .halo import HaloExchange
from .message import MessagePassingLayer
from .sampler import multi_hop_sample


def build_layers(
    dims: list[int], seed: int = 0
) -> list[MessagePassingLayer]:
    """Create stacked message-passing layers with deterministic init."""
    generator = torch.Generator(device="cpu").manual_seed(seed)
    layers = []
    for in_dim, out_dim in zip(dims[:-1], dims[1:]):
        layer = MessagePassingLayer(in_dim, out_dim)
        with torch.no_grad():
            for parameter in layer.parameters():
                parameter.copy_(
                    torch.empty(parameter.shape).normal_(generator=generator)
                )
        layers.append(layer)
    return layers


@dataclass
class TrainingOutput:
    embeddings: torch.Tensor
    node_feature_grad: torch.Tensor
    edge_weight_grad: torch.Tensor
    parameter_grads: list[torch.Tensor]
    loss: torch.Tensor
    halo_exchange: HaloExchange | None = None
    latency_seconds: float = 0.0
    transmitted_rows: int = 0
    naive_requests: int = 0
    redundant_ratio: float = 0.0
    extras: dict = field(default_factory=dict)


def _scatter_outputs(
    partials: list[tuple[torch.Tensor, torch.Tensor]],
    num_nodes: int,
    feature_dim: int,
    dtype: torch.dtype,
    base: torch.Tensor,
) -> torch.Tensor:
    """All-reduce shard outputs, preserving skip rows for zero-in-degree nodes.

    The buffer starts from the current hidden tensor so owned nodes that
    received no incoming edge at this hop retain their own transformed feature
    (the message-passing zero-degree fallback). Each node that was aggregated
    is owned by exactly one shard, hence its row is overwritten once.
    """
    gathered = base.clone()
    for owned_nodes, partial in partials:
        if owned_nodes.numel() == 0:
            continue
        gathered.index_copy_(0, owned_nodes, partial)
    return gathered


class FullGraphReference:
    """Single-replica full-graph sampling trainer (numerical ground truth)."""

    def __init__(
        self,
        graph: WeightedDiGraph,
        fanouts: list[int],
        layer_dims: list[int],
        seed: int = 0,
        sample_seed: int = 1234,
    ) -> None:
        self.graph = graph
        self.fanouts = fanouts
        self.layers = build_layers(layer_dims, seed=seed)
        self.sample_seed = sample_seed

    def run(
        self,
        node_features: torch.Tensor,
        edge_weight: torch.Tensor,
        target_nodes: torch.Tensor,
    ) -> TrainingOutput:
        if node_features.grad is not None:
            node_features.grad = None
        if edge_weight.grad is not None:
            edge_weight.grad = None
        for layer in self.layers:
            layer.zero_grad(set_to_none=True)

        start = time.perf_counter()
        graph = self.graph
        if target_nodes.numel() == 0:
            raise ValueError("target_nodes must contain at least one node")
        sampled = multi_hop_sample(
            target_nodes, graph, self.fanouts, self.sample_seed
        )
        # Global, detached normalization statistic shared with every shard.
        incoming_norm = graph.incoming_weight_sum().detach()
        hidden = node_features
        for layer, edge_ids in zip(self.layers, sampled.hop_edge_ids):
            hidden = layer(
                hidden,
                graph.src.index_select(0, edge_ids),
                graph.dst.index_select(0, edge_ids),
                edge_weight.index_select(0, edge_ids),
                incoming_norm,
            )
        loss = hidden.index_select(0, target_nodes).sum()
        loss.backward()
        latency = time.perf_counter() - start

        parameter_grads = [
            parameter.grad.detach().clone()
            for layer in self.layers
            for parameter in layer.parameters()
        ]
        return TrainingOutput(
            embeddings=hidden.detach().clone(),
            node_feature_grad=node_features.grad.detach().clone(),
            edge_weight_grad=edge_weight.grad.detach().clone(),
            parameter_grads=parameter_grads,
            loss=loss.detach().clone(),
            latency_seconds=latency,
        )


class DistributedTrainer:
    """Partition-parallel trainer with deduplicated halo activation exchange."""

    def __init__(
        self,
        graph: WeightedDiGraph,
        partitions: list[GraphPartition],
        fanouts: list[int],
        layer_dims: list[int],
        seed: int = 0,
        sample_seed: int = 1234,
        enable_halo_cache: bool = False,
    ) -> None:
        self.graph = graph
        self.partitions = partitions
        self.fanouts = fanouts
        self.layers = build_layers(layer_dims, seed=seed)
        self.sample_seed = sample_seed
        self.enable_halo_cache = enable_halo_cache
        owner_lookup = torch.empty(graph.num_nodes, dtype=torch.long)
        for part in partitions:
            if part.owned_nodes.numel():
                owner_lookup[part.owned_nodes] = part.part_id
        self.owner_lookup = owner_lookup

    def _build_sampled_plans(
        self,
    ) -> tuple[list[list[torch.Tensor]], list[list[torch.Tensor]]]:
        """Return per-hop, per-shard owned edge ids and raw halo requests.

        Each shard runs the deterministic sampler once over its owned seed
        nodes. Because sampling is a pure function of the node id and seed,
        the union of destination-owned edge ids across shards is exactly the
        full-graph sampled edge set, with no edge duplicated.
        """
        graph = self.graph
        owned_edges_per_hop: list[list[torch.Tensor]] = []
        halo_requests_per_hop: list[list[torch.Tensor]] = []
        shard_samples = []
        for part in self.partitions:
            if part.is_empty:
                shard_samples.append(None)
                continue
            shard_samples.append(
                multi_hop_sample(
                    part.owned_nodes, graph, self.fanouts, self.sample_seed
                )
            )

        for hop, _fanout in enumerate(self.fanouts):
            edge_buckets: list[torch.Tensor] = []
            halo_buckets: list[torch.Tensor] = []
            for part in self.partitions:
                if part.is_empty:
                    edge_buckets.append(torch.empty(0, dtype=torch.long))
                    halo_buckets.append(torch.empty(0, dtype=torch.long))
                    continue
                edge_ids = shard_samples[part.part_id].hop_edge_ids[hop]
                owned_mask = self.owner_lookup[graph.dst[edge_ids]] == part.part_id
                local_edge_ids = edge_ids[owned_mask]
                edge_buckets.append(local_edge_ids)
                remote_mask = (
                    self.owner_lookup[graph.src[local_edge_ids]] != part.part_id
                )
                # Raw, repeated occurrences: the transport dedups this set.
                halo_buckets.append(graph.src[local_edge_ids][remote_mask])
            owned_edges_per_hop.append(edge_buckets)
            halo_requests_per_hop.append(halo_buckets)
        return owned_edges_per_hop, halo_requests_per_hop

    def run(
        self,
        node_features: torch.Tensor,
        edge_weight: torch.Tensor,
        target_nodes: torch.Tensor,
    ) -> TrainingOutput:
        node_features.grad = None
        edge_weight.grad = None
        for layer in self.layers:
            layer.zero_grad(set_to_none=True)

        start = time.perf_counter()
        graph = self.graph
        num_nodes = graph.num_nodes
        if target_nodes.numel() == 0:
            raise ValueError("target_nodes must contain at least one node")
        incoming_norm = graph.incoming_weight_sum().detach()
        owned_edges_per_hop, halo_requests_per_hop = self._build_sampled_plans()
        exchange = HaloExchange.build(
            halo_requests_per_hop, enable_cache=self.enable_halo_cache
        )

        hidden = node_features
        for hop, layer in enumerate(self.layers):
            partials: list[tuple[torch.Tensor, torch.Tensor]] = []
            for part in self.partitions:
                if part.is_empty:
                    partials.append(
                        (torch.empty(0, dtype=torch.long), hidden.new_empty(0))
                    )
                    continue
                local_edge_ids = owned_edges_per_hop[hop][part.part_id]
                local_src = graph.src.index_select(0, local_edge_ids)
                local_dst = graph.dst.index_select(0, local_edge_ids)
                local_weight = edge_weight.index_select(0, local_edge_ids)

                # Account for the deduped (and optionally cached) transport
                # before the differentiable feature bank is assembled. The
                # bank below is the actual slice of ``hidden`` consumed by
                # autograd; this call only records rows crossing the boundary.
                exchange.fetch(part.part_id, hop, hidden)
                halo_nodes = exchange.plans[part.part_id].hop_nodes[hop]

                local_nodes = torch.unique(
                    torch.cat(
                        [
                            part.owned_nodes,
                            local_src,
                            local_dst,
                            halo_nodes,
                        ]
                    ),
                    sorted=True,
                )
                local_bank = hidden.index_select(0, local_nodes)
                position = torch.empty(num_nodes, dtype=torch.long)
                position[local_nodes] = torch.arange(
                    local_nodes.numel(), dtype=torch.long
                )

                local_out = layer(
                    local_bank,
                    position[local_src],
                    position[local_dst],
                    local_weight,
                    incoming_norm.index_select(0, local_nodes),
                )
                owned_positions = position[part.owned_nodes]
                partials.append(
                    (part.owned_nodes, local_out.index_select(0, owned_positions))
                )
            hidden = _scatter_outputs(
                partials,
                num_nodes,
                layer.linear.out_features,
                hidden.dtype,
                hidden,
            )

        loss = hidden.index_select(0, target_nodes).sum()
        loss.backward()
        latency = time.perf_counter() - start

        parameter_grads = [
            parameter.grad.detach().clone()
            for layer in self.layers
            for parameter in layer.parameters()
        ]
        return TrainingOutput(
            embeddings=hidden.detach().clone(),
            node_feature_grad=node_features.grad.detach().clone(),
            edge_weight_grad=edge_weight.grad.detach().clone(),
            parameter_grads=parameter_grads,
            loss=loss.detach().clone(),
            halo_exchange=exchange,
            latency_seconds=latency,
            transmitted_rows=exchange.transmitted_rows,
            naive_requests=exchange.naive_requests,
            redundant_ratio=exchange.redundant_ratio,
        )
