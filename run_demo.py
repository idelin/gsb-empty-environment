"""End-to-end acceptance demo for the HaloGNN partitioned training engine.

Usage::

    python run_demo.py

The script builds an extreme directed weighted multigraph (isolated nodes,
parallel edges, self-loops and a cross-partition hub), runs every 2..8-way
partition layout, and prints:

* max absolute forward embedding error vs the single-replica full graph;
* max absolute node-feature and edge-weight gradient errors;
* halo transmission counts and the (always zero) redundant ratio;
* distributed vs reference latency against the preset performance baseline.
"""

from __future__ import annotations

import sys
import time
from pathlib import Path

import torch

sys.path.insert(0, str(Path(__file__).resolve().parent))

from halognn import (  # noqa: E402
    DistributedTrainer,
    FullGraphReference,
    partition_graph,
)
from tests.topology import build_community_labels, build_extreme_graph  # noqa: E402

FANOUTS = [4, 3, 2]
LAYER_DIMS = [8, 16, 16, 8]
SAMPLE_SEED = 20261210
TOLERANCE = 1e-5
LATENCY_RATIO_BASELINE = 6.0


def max_abs(left: torch.Tensor, right: torch.Tensor) -> float:
    return float((left - right).abs().max().item())


def fresh_case():
    graph, node_features, edge_weight = build_extreme_graph()
    node_features = node_features.clone().requires_grad_(True)
    edge_weight = edge_weight.clone().requires_grad_(True)
    return graph, node_features, edge_weight


def main() -> int:
    torch.manual_seed(0)
    print(
        f"{'parts':>5} | {'strategy':>9} | {'fwd err':>10} | "
        f"{'node grad':>10} | {'edge grad':>10} | {'halo rows':>9} | "
        f"{'redundant':>9} | {'lat ratio':>9}"
    )
    print("-" * 92)

    all_passed = True
    for num_parts in range(2, 9):
        for strategy in ("community", "round_robin"):
            graph, node_features, edge_weight = fresh_case()
            targets = torch.arange(graph.num_nodes)
            labels = build_community_labels(graph.num_nodes, 5)
            partitions = partition_graph(
                graph, num_parts, strategy,
                labels if strategy == "community" else None,
            )

            reference = FullGraphReference(
                graph, FANOUTS, LAYER_DIMS, sample_seed=SAMPLE_SEED
            ).run(node_features, edge_weight, targets)

            graph2, node_features2, edge_weight2 = fresh_case()
            partitions2 = partition_graph(
                graph2, num_parts, strategy,
                labels if strategy == "community" else None,
            )
            distributed = DistributedTrainer(
                graph2, partitions2, FANOUTS, LAYER_DIMS,
                sample_seed=SAMPLE_SEED,
            ).run(node_features2, edge_weight2, targets)

            errors = (
                max_abs(reference.embeddings, distributed.embeddings),
                max_abs(
                    reference.node_feature_grad, distributed.node_feature_grad
                ),
                max_abs(reference.edge_weight_grad, distributed.edge_weight_grad),
            )
            ratio = distributed.latency_seconds / max(reference.latency_seconds, 1e-9)
            passed = (
                max(errors) <= TOLERANCE
                and distributed.redundant_ratio == 0.0
                and ratio <= LATENCY_RATIO_BASELINE
            )
            all_passed &= passed
            print(
                f"{num_parts:>5} | {strategy:>9} | {errors[0]:>10.2e} | "
                f"{errors[1]:>10.2e} | {errors[2]:>10.2e} | "
                f"{distributed.transmitted_rows:>9} | "
                f"{distributed.redundant_ratio:>9.2f} | {ratio:>9.2f}"
            )

    print("-" * 92)
    print(
        "tolerance 1e-5 | latency baseline x"
        f"{LATENCY_RATIO_BASELINE} | result: "
        f"{'PASS' if all_passed else 'FAIL'}"
    )
    return 0 if all_passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
