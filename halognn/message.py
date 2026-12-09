"""Edge-weight normalized message passing with zero-degree safety.

Aggregation rule for node ``v`` over its selected incoming edges
``e = (u -> v)``::

    h_v = x_v                                   if in-weight sum S_v == 0
    h_v = (1 / S_v) * sum_e w_e * phi(x_u)      otherwise

where ``S_v`` is the *global* sum of incoming edge weights over the whole
graph, not a per-shard local sum. Sharing one immutable ``S`` across shards is
what keeps a boundary hub's embedding identical to the single-replica
reference even when its edges are processed by different partitions.

Isolated nodes (``S_v == 0``) fall back to their own transformed feature via a
masked denominator, so there is no division by zero and no lost gradient.
Parallel directed edges each contribute their own weighted message and
self-loops are handled identically to ordinary edges.
"""

from __future__ import annotations

import torch
from torch import nn


def compute_incoming_norm(
    dst: torch.Tensor,
    weight: torch.Tensor,
    num_nodes: int,
) -> torch.Tensor:
    """Global per-destination incoming weight sum ``S`` (length ``num_nodes``)."""
    total = weight.new_zeros(num_nodes)
    if dst.numel():
        total.scatter_add_(0, dst.long(), weight)
    return total


class MessagePassingLayer(nn.Module):
    """One linear-transform + weight-normalized aggregation layer.

    The linear transform :math:`\\phi` holds the shared trainable parameters.
    Every partition applies the *same* module instance (simulated parameter
    replication), and gradients are all-reduced by the engine, matching a
    single-replica backward pass.
    """

    def __init__(self, in_dim: int, out_dim: int, bias: bool = True) -> None:
        super().__init__()
        self.linear = nn.Linear(in_dim, out_dim, bias=bias)

    def forward(
        self,
        node_features: torch.Tensor,
        edge_src: torch.Tensor,
        edge_dst: torch.Tensor,
        edge_weight: torch.Tensor,
        incoming_norm: torch.Tensor,
    ) -> torch.Tensor:
        """Aggregate messages and return ``[num_nodes, out_dim]`` embeddings."""
        # Follow the caller's dtype so float32 and float64 inputs both work
        # without mutating the global torch default dtype.
        self.to(node_features.dtype)
        num_nodes = node_features.shape[0]
        transformed = self.linear(node_features)
        output = transformed.clone()

        if edge_src.numel() == 0:
            # Empty partition / empty sampled hop: every node keeps its
            # transformed feature, no normalization is ever evaluated.
            return output

        messages = edge_weight.unsqueeze(1) * transformed.index_select(0, edge_src)
        aggregated = transformed.new_zeros((num_nodes, transformed.shape[1]))
        aggregated.index_add_(0, edge_dst, messages)

        safe_denominator = torch.where(
            incoming_norm > 0,
            incoming_norm,
            torch.ones_like(incoming_norm),
        )
        has_messages = (incoming_norm > 0).unsqueeze(1).to(transformed.dtype)
        normalized = aggregated / safe_denominator.unsqueeze(1)
        # Zero-in-degree nodes retain their own (transformed) feature.
        return has_messages * normalized + (1.0 - has_messages) * output
