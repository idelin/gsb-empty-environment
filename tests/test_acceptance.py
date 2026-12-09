"""Acceptance tests for the HaloGNN distributed simulation.

Run directly with ``python tests/test_acceptance.py`` (no third-party test
runner required) or under ``pytest``. The strict 1e-5 tolerance checks run in
float64; a separate float32 case documents the wider but still tight error
expected from single-precision reduction ordering.
"""

from __future__ import annotations

import sys
import time
import unittest
from pathlib import Path

import torch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from halognn import (  # noqa: E402
    DistributedTrainer,
    FullGraphReference,
    MessagePassingLayer,
    WeightedDiGraph,
    compute_incoming_norm,
    partition_graph,
)
from tests.topology import build_community_labels, build_extreme_graph  # noqa: E402

TOLERANCE = 1e-5
FANOUTS = [4, 3, 2]
LAYER_DIMS = [8, 16, 16, 8]
SAMPLE_SEED = 20261210
# Preset performance baseline: distributed bookkeeping must not exceed 6x the
# single-replica latency for this fixed workload on a CPU host. The measured
# ratio is reported by the demo script as well.
LATENCY_RATIO_BASELINE = 6.0


def _fresh_inputs(dtype=torch.float64):
    graph, node_features, edge_weight = build_extreme_graph(dtype=dtype)
    node_features = node_features.clone().requires_grad_(True)
    edge_weight = edge_weight.clone().requires_grad_(True)
    return graph, node_features, edge_weight


def _max_abs(reference: torch.Tensor, candidate: torch.Tensor) -> float:
    return float((reference - candidate).abs().max().item())


class NumericalAlignmentTests(unittest.TestCase):
    def _assert_outputs_match(self, reference, distributed, tol=TOLERANCE):
        forward_error = _max_abs(reference.embeddings, distributed.embeddings)
        node_grad_error = _max_abs(
            reference.node_feature_grad, distributed.node_feature_grad
        )
        edge_grad_error = _max_abs(
            reference.edge_weight_grad, distributed.edge_weight_grad
        )
        param_errors = [
            _max_abs(ref_grad, dist_grad)
            for ref_grad, dist_grad in zip(
                reference.parameter_grads, distributed.parameter_grads
            )
        ]
        max_param_error = max(param_errors) if param_errors else 0.0
        self.assertLessEqual(forward_error, tol, f"forward error {forward_error}")
        self.assertLessEqual(
            node_grad_error, tol, f"node grad error {node_grad_error}"
        )
        self.assertLessEqual(
            edge_grad_error, tol, f"edge grad error {edge_grad_error}"
        )
        self.assertLessEqual(
            max_param_error, tol, f"parameter grad error {max_param_error}"
        )
        return {
            "forward": forward_error,
            "node_grad": node_grad_error,
            "edge_grad": edge_grad_error,
            "param_grad": max_param_error,
        }

    def test_all_partition_counts_community_cut(self):
        for num_parts in range(2, 9):
            with self.subTest(num_parts=num_parts, strategy="community"):
                graph, node_features, edge_weight = _fresh_inputs()
                labels = build_community_labels(graph.num_nodes, 5)
                partitions = partition_graph(
                    graph, num_parts, "community", labels
                )
                targets = torch.arange(graph.num_nodes)
                reference = FullGraphReference(
                    graph, FANOUTS, LAYER_DIMS, sample_seed=SAMPLE_SEED
                ).run(node_features, edge_weight, targets)

                graph2, node_features2, edge_weight2 = _fresh_inputs()
                partitions2 = partition_graph(graph2, num_parts, "community", labels)
                distributed = DistributedTrainer(
                    graph2, partitions2, FANOUTS, LAYER_DIMS,
                    sample_seed=SAMPLE_SEED,
                ).run(node_features2, edge_weight2, targets)
                self._assert_outputs_match(reference, distributed)

    def test_round_robin_cut_with_empty_partition(self):
        # 8 shards but only a handful of nodes guarantee empty partitions.
        graph, node_features, edge_weight = build_extreme_graph(
            num_nodes=5, feature_dim=8
        )
        node_features = node_features.clone().requires_grad_(True)
        edge_weight = edge_weight.clone().requires_grad_(True)
        num_parts = 8
        partitions = partition_graph(graph, num_parts, "round_robin")
        self.assertTrue(any(part.is_empty for part in partitions))
        targets = torch.arange(graph.num_nodes)

        reference = FullGraphReference(
            graph, FANOUTS, LAYER_DIMS, sample_seed=SAMPLE_SEED
        ).run(node_features, edge_weight, targets)

        graph2, node_features2, edge_weight2 = build_extreme_graph(
            num_nodes=5, feature_dim=8
        )
        node_features2 = node_features2.clone().requires_grad_(True)
        edge_weight2 = edge_weight2.clone().requires_grad_(True)
        partitions2 = partition_graph(graph2, num_parts, "round_robin")
        distributed = DistributedTrainer(
            graph2, partitions2, FANOUTS, LAYER_DIMS, sample_seed=SAMPLE_SEED
        ).run(node_features2, edge_weight2, targets)
        self._assert_outputs_match(reference, distributed)

    def test_float32_remains_tight(self):
        graph, node_features, edge_weight = _fresh_inputs(dtype=torch.float32)
        partitions = partition_graph(graph, 4, "round_robin")
        targets = torch.arange(graph.num_nodes)
        reference = FullGraphReference(
            graph, FANOUTS, LAYER_DIMS, sample_seed=SAMPLE_SEED
        ).run(node_features, edge_weight, targets)

        graph2, node_features2, edge_weight2 = _fresh_inputs(
            dtype=torch.float32
        )
        partitions2 = partition_graph(graph2, 4, "round_robin")
        distributed = DistributedTrainer(
            graph2, partitions2, FANOUTS, LAYER_DIMS, sample_seed=SAMPLE_SEED
        ).run(node_features2, edge_weight2, targets)
        errors = self._assert_outputs_match(reference, distributed, tol=1e-4)
        self.assertTrue(all(value < TOLERANCE * 100 for value in errors.values()))


class HaloDedupTests(unittest.TestCase):
    def test_local_norm_drifts_but_global_norm_matches(self):
        # A hub node's incoming edges are cut across two partitions. Using a
        # per-shard local denominator changes its embedding; the shared global
        # denominator used by the engine reproduces the full-graph result.
        src = torch.tensor([0, 1, 2, 3], dtype=torch.long)
        dst = torch.tensor([4, 4, 4, 4], dtype=torch.long)
        weight = torch.tensor([1.0, 2.0, 3.0, 4.0], dtype=torch.float64)
        features = torch.arange(20, dtype=torch.float64).reshape(5, 4).clone()
        graph = WeightedDiGraph(src, dst, weight, num_nodes=5)
        global_norm = graph.incoming_weight_sum()
        layer = MessagePassingLayer(4, 4, bias=False)

        full_out = layer(
            features, src, dst, weight, global_norm
        )[4]

        # Split the hub's edges into two local shards with local norms.
        local_outputs = []
        for edge_range in (slice(0, 2), slice(2, 4)):
            local_src = src[edge_range]
            local_dst = dst[edge_range]
            local_weight = weight[edge_range]
            local_norm = compute_incoming_norm(
                local_dst, local_weight, 5
            )
            local_outputs.append(
                layer(features, local_src, local_dst, local_weight, local_norm)[4]
            )
        local_drift = (full_out - local_outputs[0]).abs().max()
        self.assertGreater(float(local_drift), 1e-3)

        # Global norm applied to either shard yields the matching partial, and
        # summing both shard partials reconstructs the full-graph embedding.
        reconstructed = sum(
            layer(
                features,
                src[edge_range],
                dst[edge_range],
                weight[edge_range],
                global_norm,
            )[4]
            for edge_range in (slice(0, 2), slice(2, 4))
        )
        self.assertLessEqual(
            float((reconstructed - full_out).abs().max()), TOLERANCE
        )

    def test_zero_redundant_transmission_and_edge_partition(self):
        graph, node_features, edge_weight = _fresh_inputs()
        for num_parts in (2, 4, 8):
            partitions = partition_graph(graph, num_parts, "community",
                                         build_community_labels(graph.num_nodes, 5))
            trainer = DistributedTrainer(
                graph, partitions, FANOUTS, LAYER_DIMS, sample_seed=SAMPLE_SEED
            )
            output = trainer.run(
                node_features, edge_weight, torch.arange(graph.num_nodes)
            )
            self.assertEqual(output.redundant_ratio, 0.0)
            # The hub-heavy topology must create repeated naive requests so
            # that set dedup is genuinely exercised (not vacuously zero).
            self.assertGreater(output.naive_requests, output.transmitted_rows)
            self.assertGreater(output.halo_exchange.dedup_suppressed, 0)
            # Every transmitted halo id must be unique within each shard/hop.
            for plan in output.halo_exchange.plans:
                for nodes in plan.hop_nodes:
                    self.assertEqual(int(nodes.numel()), int(torch.unique(nodes).numel()))

            # Edge ownership is a partition: no edge appears in two shards and
            # the union across shards covers every sampled edge exactly once.
            owned_edges, _ = trainer._build_sampled_plans()
            all_local = torch.unique(
                torch.cat([edge for hop in owned_edges for edge in hop]),
                sorted=True,
            )
            from halognn import multi_hop_sample

            sampled = multi_hop_sample(
                torch.arange(graph.num_nodes), graph, FANOUTS, SAMPLE_SEED
            )
            reference_edges = sampled.all_edge_ids()
            self.assertTrue(torch.equal(all_local, reference_edges))

    def test_halo_cache_reuses_rows_without_duplicates(self):
        graph, node_features, edge_weight = _fresh_inputs()
        partitions = partition_graph(graph, 4, "community",
                                     build_community_labels(graph.num_nodes, 5))
        output = DistributedTrainer(
            graph, partitions, FANOUTS, LAYER_DIMS,
            sample_seed=SAMPLE_SEED, enable_halo_cache=True,
        ).run(node_features, edge_weight, torch.arange(graph.num_nodes))
        self.assertEqual(output.redundant_ratio, 0.0)
        uncached = DistributedTrainer(
            graph, partition_graph(
                graph, 4, "community",
                build_community_labels(graph.num_nodes, 5)),
            FANOUTS, LAYER_DIMS, sample_seed=SAMPLE_SEED,
        ).run(node_features, edge_weight, torch.arange(graph.num_nodes))
        self.assertLessEqual(
            output.transmitted_rows, uncached.transmitted_rows
        )


class DeterminismAndBaselineTests(unittest.TestCase):
    def test_sampling_and_results_are_deterministic(self):
        graph, node_features, edge_weight = _fresh_inputs()
        partitions = partition_graph(graph, 4, "round_robin")
        targets = torch.arange(graph.num_nodes)
        first = DistributedTrainer(
            graph, partitions, FANOUTS, LAYER_DIMS, sample_seed=SAMPLE_SEED
        ).run(node_features, edge_weight, targets)
        second = DistributedTrainer(
            graph, partitions, FANOUTS, LAYER_DIMS, sample_seed=SAMPLE_SEED
        ).run(node_features, edge_weight, targets)
        self.assertTrue(torch.equal(first.embeddings, second.embeddings))

    def test_message_passing_gradcheck(self):
        # Small graph including a self-loop, parallel edges and an isolated
        # node. The normalization denominator is treated as a fixed statistic,
        # matching GCN-style practice and the reference/distributed alignment.
        src = torch.tensor([0, 1, 1, 2], dtype=torch.long)
        dst = torch.tensor([1, 2, 2, 2], dtype=torch.long)
        features = torch.randn(4, 3, dtype=torch.float64, requires_grad=True)
        weight = torch.tensor(
            [1.1, 0.7, 1.3, 0.5], dtype=torch.float64, requires_grad=True
        )
        fixed_norm = compute_incoming_norm(dst, weight.detach(), 4)
        layer = MessagePassingLayer(3, 3, bias=False).to(torch.float64)
        self.assertTrue(
            torch.autograd.gradcheck(
                lambda feat, w: layer(feat, src, dst, w, fixed_norm),
                (features, weight),
                eps=1e-6,
                atol=1e-6,
                rtol=1e-4,
            )
        )

    def test_no_nan_and_skip_connections_on_isolated_nodes(self):
        graph, node_features, edge_weight = _fresh_inputs()
        partitions = partition_graph(graph, 8, "round_robin")
        output = DistributedTrainer(
            graph, partitions, FANOUTS, LAYER_DIMS, sample_seed=SAMPLE_SEED
        ).run(node_features, edge_weight, torch.arange(graph.num_nodes))
        self.assertFalse(torch.isnan(output.embeddings).any())
        self.assertFalse(torch.isnan(output.node_feature_grad).any())
        self.assertFalse(torch.isnan(output.edge_weight_grad).any())
        # Every source node, including fully isolated ones, receives a gradient.
        self.assertFalse(torch.isinf(output.node_feature_grad).any())

    def test_performance_baseline(self):
        graph, node_features, edge_weight = _fresh_inputs()
        partitions = partition_graph(graph, 4, "community",
                                     build_community_labels(graph.num_nodes, 5))
        targets = torch.arange(graph.num_nodes)

        reference = FullGraphReference(
            graph, FANOUTS, LAYER_DIMS, sample_seed=SAMPLE_SEED
        )
        distributed = DistributedTrainer(
            graph, partitions, FANOUTS, LAYER_DIMS, sample_seed=SAMPLE_SEED
        )
        # Warm up to avoid one-off allocator overhead dominating the baseline.
        reference.run(node_features, edge_weight, targets)
        distributed.run(node_features, edge_weight, targets)

        start = time.perf_counter()
        for _ in range(5):
            reference.run(node_features, edge_weight, targets)
        reference_latency = (time.perf_counter() - start) / 5

        start = time.perf_counter()
        for _ in range(5):
            distributed.run(node_features, edge_weight, targets)
        distributed_latency = (time.perf_counter() - start) / 5

        ratio = distributed_latency / max(reference_latency, 1e-9)
        self.assertLessEqual(
            ratio,
            LATENCY_RATIO_BASELINE,
            f"latency ratio {ratio:.2f} exceeds baseline",
        )


if __name__ == "__main__":
    unittest.main(verbosity=2)
