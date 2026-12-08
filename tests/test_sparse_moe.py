"""Behavioral tests for deterministic sparse routing and dispatch."""

from __future__ import annotations

import copy
import unittest

try:
    import torch
    from torch import nn

    from sparse_moe import (
        MLPExpert,
        SparseMoE,
        TopKRouter,
        build_routing_plan,
        combine_shard_outputs,
        compute_capacity,
        load_balance_loss,
        load_balance_stats,
        route_and_dispatch,
        route_shards,
        topk_gating,
    )
except ImportError:  # pragma: no cover - keeps collection usable without PyTorch
    torch = None


def _make_experts(num_experts: int, hidden_dim: int, seed: int) -> nn.ModuleList:
    generator = torch.Generator().manual_seed(seed)
    experts = []
    for _ in range(num_experts):
        layer = nn.Linear(hidden_dim, hidden_dim, bias=True, dtype=torch.float64)
        with torch.no_grad():
            layer.weight.copy_(
                torch.randn(hidden_dim, hidden_dim, generator=generator, dtype=torch.float64)
                / hidden_dim**0.5
            )
            layer.bias.copy_(
                torch.randn(hidden_dim, generator=generator, dtype=torch.float64)
                / hidden_dim**0.5
            )
        experts.append(layer)
    return nn.ModuleList(experts)


def _combine_meta(results):
    ids = torch.cat([result.token_ids for result in results], dim=0)
    selected = torch.cat([result.selected_experts for result in results], dim=0)
    accepted = torch.cat([result.accepted for result in results], dim=0)
    weights = torch.cat([result.weights for result in results], dim=0)
    order = torch.argsort(ids, stable=True)
    return (
        ids.index_select(0, order),
        selected.index_select(0, order),
        accepted.index_select(0, order),
        weights.index_select(0, order),
    )


@unittest.skipIf(torch is None, "PyTorch is required")
class RoutingTests(unittest.TestCase):
    def test_tie_break_uses_lower_expert_index(self):
        scores = torch.zeros(4, 5, dtype=torch.float64)
        gating = topk_gating(scores, 3)
        expected = torch.arange(3).repeat(4, 1)
        self.assertTrue(torch.equal(gating.expert_indices, expected))
        self.assertTrue(torch.allclose(gating.weights, torch.full((4, 3), 1.0 / 3.0, dtype=torch.float64)))

    def test_capacity_is_global_and_tie_break_uses_token_id(self):
        scores = torch.zeros(6, 3, dtype=torch.float64)
        token_ids = torch.tensor([11, 3, 7, 1, 9, 5])
        plan = build_routing_plan(
            scores,
            top_k=1,
            capacity=2,
            token_ids=token_ids,
        )
        accepted_ids = plan.token_ids[plan.accepted[:, 0]]
        self.assertEqual(accepted_ids.tolist(), [1, 3])
        self.assertTrue(torch.all(plan.selected_experts[:, 0] == 0))

    def test_empty_stats_do_not_change_global_aux_loss(self):
        scores = torch.randn(8, 4, dtype=torch.float64, generator=torch.Generator().manual_seed(1))
        gating = topk_gating(scores, 2)
        global_stats = load_balance_stats(gating.gate_probs, gating.expert_indices)
        first = load_balance_stats(gating.gate_probs[:3], gating.expert_indices[:3])
        empty = load_balance_stats(gating.gate_probs[:0], gating.expert_indices[:0])
        last = load_balance_stats(gating.gate_probs[3:], gating.expert_indices[3:])
        merged = first.merge(empty).merge(last)
        self.assertTrue(
            torch.allclose(merged.loss(), global_stats.loss(), rtol=0.0, atol=1e-14)
        )

    def test_all_tokens_to_one_expert(self):
        scores = torch.zeros(9, 3, dtype=torch.float64)
        scores[:, 0] = 100.0
        gating = topk_gating(scores, 1)
        loss = load_balance_loss(gating.gate_probs, gating.expert_indices)
        self.assertTrue(torch.allclose(loss, torch.tensor(3.0, dtype=torch.float64), atol=1e-12))

    def test_capacity_zero_is_identity_passthrough(self):
        hidden = torch.randn(7, 5, dtype=torch.float64, generator=torch.Generator().manual_seed(2))
        scores = torch.randn(7, 3, dtype=torch.float64, generator=torch.Generator().manual_seed(3))
        experts = _make_experts(3, 5, seed=4)
        plan = build_routing_plan(scores, top_k=2, capacity=0)
        result = route_and_dispatch(hidden, scores, experts, plan=plan)
        self.assertTrue(torch.equal(result.output, hidden))
        self.assertTrue(result.overflow_mask.all())

    def test_shards_shuffles_and_empty_replica_are_equivalent(self):
        num_tokens, num_experts, hidden_dim, top_k = 11, 4, 6, 2
        generator = torch.Generator().manual_seed(10)
        hidden = torch.randn(num_tokens, hidden_dim, dtype=torch.float64, generator=generator)
        scores = torch.randn(num_tokens, num_experts, dtype=torch.float64, generator=generator)
        token_ids = torch.tensor([17, 2, 30, 5, 11, 23, 8, 14, 1, 26, 19])
        router = TopKRouter(
            num_experts,
            top_k,
            capacity_factor=0.65,
            score_mode="logits",
            weight_mode="topk_softmax",
        )
        plan = router.plan(scores, token_ids=token_ids)

        full_experts = _make_experts(num_experts, hidden_dim, seed=20)
        full_result = route_and_dispatch(
            hidden,
            scores,
            full_experts,
            plan=plan,
            token_ids=token_ids,
            router=router,
        )

        shard_indices = [
            torch.tensor([6, 1, 9]),
            torch.tensor([], dtype=torch.long),
            torch.tensor([0, 8, 3]),
            torch.tensor([10, 4]),
            torch.tensor([7, 5, 2]),
        ]
        hidden_shards = []
        score_shards = []
        id_shards = []
        for indices in shard_indices:
            shard_hidden = hidden.index_select(0, indices)
            shard_scores = scores.index_select(0, indices)
            shard_ids = token_ids.index_select(0, indices)
            local_order = torch.argsort(
                torch.rand(len(indices), generator=torch.Generator().manual_seed(31 + len(indices))),
                stable=True,
            )
            hidden_shards.append(shard_hidden.index_select(0, local_order))
            score_shards.append(shard_scores.index_select(0, local_order))
            id_shards.append(shard_ids.index_select(0, local_order))

        shard_experts = copy.deepcopy(full_experts)
        shard_results, returned_plan = route_shards(
            hidden_shards,
            score_shards,
            id_shards,
            shard_experts,
            plan=plan,
            router=router,
        )
        self.assertIs(returned_plan, plan)
        self.assertEqual(shard_results[1].output.shape, (0, hidden_dim))

        full_sorted = combine_shard_outputs([full_result.output], [token_ids])
        shard_sorted = combine_shard_outputs(
            [result.output for result in shard_results],
            [result.token_ids for result in shard_results],
        )
        self.assertTrue(torch.allclose(full_sorted, shard_sorted, rtol=1e-10, atol=1e-12))
        self.assertTrue(
            torch.allclose(full_result.aux_loss, shard_results[0].aux_loss, rtol=0.0, atol=0.0)
        )

        full_ids, full_selected, full_accepted, full_weights = _combine_meta([full_result])
        shard_ids, shard_selected, shard_accepted, shard_weights = _combine_meta(shard_results)
        self.assertTrue(torch.equal(full_ids, shard_ids))
        self.assertTrue(torch.equal(full_selected, shard_selected))
        self.assertTrue(torch.equal(full_accepted, shard_accepted))
        self.assertTrue(torch.allclose(full_weights, shard_weights, rtol=0.0, atol=1e-14))

    def test_expert_gradients_match_across_shards(self):
        num_tokens, num_experts, hidden_dim, top_k = 9, 3, 4, 2
        generator = torch.Generator().manual_seed(40)
        full_hidden = torch.randn(
            num_tokens, hidden_dim, dtype=torch.float64, generator=generator
        )
        full_scores = torch.randn(
            num_tokens, num_experts, dtype=torch.float64, generator=generator
        )
        token_ids = torch.tensor([40, 3, 24, 7, 16, 1, 35, 12, 29])
        router = TopKRouter(num_experts, top_k, capacity_factor=0.9)
        plan = router.plan(full_scores, token_ids=token_ids)

        full_experts = _make_experts(num_experts, hidden_dim, seed=41)
        full_result = route_and_dispatch(
            full_hidden,
            full_scores,
            full_experts,
            plan=plan,
            token_ids=token_ids,
            router=router,
        )
        full_loss = full_result.output.sum() + full_result.aux_loss
        full_loss.backward()

        splits = [torch.tensor([0, 2, 5]), torch.tensor([1, 6]), torch.tensor([3, 4, 7, 8])]
        shard_experts = copy.deepcopy(full_experts)
        for parameter in shard_experts.parameters():
            parameter.grad = None
        shard_results, _ = route_shards(
            [full_hidden.index_select(0, split) for split in splits],
            [full_scores.index_select(0, split) for split in splits],
            [token_ids.index_select(0, split) for split in splits],
            shard_experts,
            plan=plan,
            router=router,
        )
        shard_loss = sum(result.output.sum() for result in shard_results) + shard_results[0].aux_loss
        shard_loss.backward()

        for full_expert, shard_expert in zip(full_experts, shard_experts):
            self.assertIsNotNone(full_expert.weight.grad)
            self.assertIsNotNone(shard_expert.weight.grad)
            self.assertTrue(
                torch.allclose(
                    full_expert.weight.grad,
                    shard_expert.weight.grad,
                    rtol=1e-10,
                    atol=1e-12,
                )
            )
            self.assertTrue(
                torch.allclose(
                    full_expert.bias.grad,
                    shard_expert.bias.grad,
                    rtol=1e-10,
                    atol=1e-12,
                )
            )


@unittest.skipIf(torch is None, "PyTorch is required")
class LayerTests(unittest.TestCase):
    def test_sparse_moe_backward_and_degenerate_replica(self):
        torch.manual_seed(50)
        layer = SparseMoE(
            num_experts=3,
            input_dim=5,
            hidden_dim=7,
            top_k=3,
            capacity_factor=1.0,
            experts=[MLPExpert(5, 7) for _ in range(3)],
        ).double()
        hidden = torch.randn(6, 5, dtype=torch.float64, requires_grad=True)
        output, aux_loss = layer(hidden)
        (output.sum() + aux_loss).backward()
        self.assertIsNotNone(layer.gate.weight.grad)
        self.assertTrue(torch.isfinite(layer.gate.weight.grad).all())
        for expert in layer.experts:
            self.assertIsNotNone(expert.fc1.weight.grad)
            self.assertTrue(torch.isfinite(expert.fc1.weight.grad).all())

    def test_empty_forward_is_finite(self):
        torch.manual_seed(51)
        layer = SparseMoE(num_experts=2, input_dim=4, top_k=2).double()
        empty = torch.empty(0, 4, dtype=torch.float64)
        output, aux_loss = layer(empty)
        self.assertEqual(output.shape, (0, 4))
        self.assertTrue(torch.isfinite(aux_loss))
        self.assertEqual(aux_loss.item(), 0.0)


@unittest.skipIf(torch is None, "PyTorch is required")
class CapacityFormulaTests(unittest.TestCase):
    def test_formula(self):
        self.assertEqual(compute_capacity(10, 4, top_k=2, capacity_factor=1.0), 5)
        self.assertEqual(compute_capacity(10, 4, top_k=2, capacity_factor=0.5), 3)
        self.assertEqual(compute_capacity(0, 4, top_k=2, capacity_factor=1.0), 0)


if __name__ == "__main__":
    unittest.main()
