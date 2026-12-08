"""Numerical and gradient alignment tests for the cross-replica GRPO module.

Run with:

    python -m unittest tests.test_grpo_cross_replica -v

or:

    pytest -q

These tests require CPU PyTorch only.
"""

from __future__ import annotations

import copy
import sys
import unittest
from pathlib import Path

import torch
import torch.nn.functional as F

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from grpo import (  # noqa: E402
    GRPOConfig,
    GRPOShard,
    ChunkedGRPOPolicy,
    chunked_token_log_probs,
    compute_group_advantages,
    cross_replica_grpo_loss,
    align_response_mask,
    aggregate_replica_gradients,
)


def full_sequence_log_probs(model: ChunkedGRPOPolicy, input_ids: torch.Tensor) -> torch.Tensor:
    """Single-machine full-vocabulary shifted log-likelihood reference."""

    logits = model(input_ids[:, :-1])
    log_probabilities = F.log_softmax(logits, dim=-1)
    targets = input_ids[:, 1:]
    return log_probabilities.gather(-1, targets.unsqueeze(-1)).squeeze(-1)


def gradient_snapshot(model: torch.nn.Module) -> dict[str, torch.Tensor]:
    return {
        name: parameter.grad.detach().clone()
        for name, parameter in model.named_parameters()
        if parameter.grad is not None
    }


def make_policy(seed: int, vocab_size: int, hidden_size: int = 12) -> ChunkedGRPOPolicy:
    torch.manual_seed(seed)
    model = ChunkedGRPOPolicy(
        vocab_size=vocab_size,
        hidden_size=hidden_size,
        num_layers=2,
    )
    return model.double()


def make_dataset(seed: int = 20261209, batch_size: int = 13, seq_len: int = 9, vocab_size: int = 37):
    generator = torch.Generator().manual_seed(seed)
    input_ids = torch.randint(0, vocab_size, (batch_size, seq_len), generator=generator)

    # Irregular PromptGroupID sizes; the first group has identical rewards and
    # therefore exercises the zero-variance guard.
    group_ids = (
        ["zero-variance"] * 4
        + ["mixed-a"] * 3
        + ["mixed-b"] * 2
        + ["mixed-c"] * 4
    )
    rewards = torch.tensor(
        [0.25, 0.25, 0.25, 0.25,
         0.10, 0.50, 0.90,
         -1.00, 1.00,
         0.00, 0.20, 0.40, 0.60],
        dtype=torch.float64,
    )

    response_length = seq_len - 1
    response_mask = torch.zeros(batch_size, response_length, dtype=torch.bool)
    for row in range(batch_size):
        length = 1 + int(torch.randint(0, response_length, (1,), generator=generator).item())
        max_start = response_length - length
        start = (
            0
            if max_start == 0
            else int(torch.randint(0, max_start + 1, (1,), generator=generator).item())
        )
        response_mask[row, start : start + length] = True

    permutation = torch.randperm(batch_size, generator=generator)
    input_ids = input_ids[permutation]
    rewards = rewards[permutation]
    response_mask = response_mask[permutation]
    group_ids = [group_ids[index] for index in permutation.tolist()]
    return input_ids, rewards, response_mask, group_ids


def make_scattered_shards(
    input_ids: torch.Tensor,
    rewards: torch.Tensor,
    response_mask: torch.Tensor,
    group_ids: list[str],
    old_log_probs: torch.Tensor,
    ref_log_probs: torch.Tensor | None,
    replica_count: int,
    vocab_size: int,
    chunk_size: int = 7,
) -> list[GRPOShard]:
    batch_size = input_ids.shape[0]
    shards: list[GRPOShard] = []
    for replica in range(replica_count):
        indices = [row for row in range(batch_size) if row % replica_count == replica]
        if not indices:
            continue
        index_tensor = torch.tensor(indices, dtype=torch.long)
        shards.append(
            GRPOShard(
                group_ids=[group_ids[row] for row in indices],
                rewards=rewards[index_tensor],
                response_mask=response_mask[index_tensor],
                input_ids=input_ids[index_tensor],
                old_log_probs=old_log_probs[index_tensor],
                ref_log_probs=(
                    ref_log_probs[index_tensor] if ref_log_probs is not None else None
                ),
                vocab_size=vocab_size,
                chunk_size=chunk_size,
            )
        )
    return shards


def reference_full_batch_loss(
    policy: ChunkedGRPOPolicy,
    input_ids: torch.Tensor,
    response_mask: torch.Tensor,
    group_ids: list[str],
    rewards: torch.Tensor,
    old_log_probs: torch.Tensor,
    ref_log_probs: torch.Tensor,
    config: GRPOConfig,
) -> torch.Tensor:
    group_advantage = compute_group_advantages(
        group_ids, rewards, config.advantage_epsilon
    )
    advantages = group_advantage.values[:, None]
    new_log_probs = full_sequence_log_probs(policy, input_ids)

    log_ratio = new_log_probs - old_log_probs
    ratio = torch.exp(log_ratio)
    clipped_ratio = torch.clamp(
        ratio, 1.0 - config.clip_epsilon, 1.0 + config.clip_epsilon
    )
    surrogate = torch.minimum(
        ratio * advantages, clipped_ratio * advantages
    )
    policy_loss = -(surrogate * response_mask.to(torch.float64)).sum()
    policy_loss = policy_loss / response_mask.sum().to(torch.float64)

    kl_log_ratio = ref_log_probs - new_log_probs
    kl = torch.exp(kl_log_ratio) - kl_log_ratio - 1.0
    kl_loss = (kl * response_mask.to(torch.float64)).sum()
    kl_loss = kl_loss / response_mask.sum().to(torch.float64)
    return policy_loss + config.kl_coef * kl_loss


class ChunkedLogProbTests(unittest.TestCase):
    def test_chunked_log_prob_and_gradients_match_full_vocabulary(self) -> None:
        torch.manual_seed(41)
        vocab_size, hidden_size = 53, 10
        batch_size, seq_len = 3, 7
        model = make_policy(7, vocab_size, hidden_size)
        input_ids = torch.randint(0, vocab_size, (batch_size, seq_len))
        context = input_ids[:, :-1]
        targets = input_ids[:, 1:]

        full_log_probs = full_sequence_log_probs(model, input_ids)
        full_loss = full_log_probs.sum()
        full_loss.backward()
        full_gradients = gradient_snapshot(model)
        model.zero_grad(set_to_none=True)

        requested_widths: list[int] = []

        def chunk_logits_fn(start: int, end: int) -> torch.Tensor:
            chunk = model.chunk_logits(context, start, end)
            requested_widths.append(int(chunk.shape[-1]))
            return chunk

        chunked_log_probs = chunked_token_log_probs(
            chunk_logits_fn,
            targets,
            vocab_size,
            chunk_size=13,
            graph_inputs=tuple(model.parameters()),
        )
        torch.testing.assert_close(
            chunked_log_probs, full_log_probs, rtol=1e-12, atol=1e-12
        )
        chunked_log_probs.sum().backward()
        chunked_gradients = gradient_snapshot(model)

        self.assertEqual(set(full_gradients), set(chunked_gradients))
        for name in full_gradients:
            torch.testing.assert_close(
                chunked_gradients[name],
                full_gradients[name],
                rtol=1e-11,
                atol=1e-11,
                msg=f"gradient mismatch for {name}",
            )
        self.assertTrue(requested_widths)
        self.assertTrue(all(width <= 13 for width in requested_widths))
        self.assertEqual(max(requested_widths), 13)

    def test_full_sequence_mask_is_shifted_to_target_positions(self) -> None:
        target_mask = torch.tensor(
            [[True, False, True], [False, True, True]], dtype=torch.bool
        )
        full_mask = torch.zeros(2, 4, dtype=torch.bool)
        full_mask[:, 1:] = target_mask
        aligned = align_response_mask(full_mask, (2, 3), shift=1)
        torch.testing.assert_close(aligned, target_mask)

    def test_target_aligned_mask_is_not_reshaped(self) -> None:
        target_mask = torch.ones(2, 5, dtype=torch.bool)
        aligned = align_response_mask(target_mask, (2, 5), shift=1)
        self.assertEqual(aligned.shape, (2, 5))
        self.assertTrue(torch.all(aligned))


class CrossReplicaAlignmentTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.config = GRPOConfig(
            clip_epsilon=0.2,
            kl_coef=0.04,
            advantage_epsilon=1e-8,
            vocab_chunk_size=7,
        )
        (
            cls.input_ids,
            cls.rewards,
            cls.response_mask,
            cls.group_ids,
        ) = make_dataset()
        cls.vocab_size = 37
        cls.policy = make_policy(101, cls.vocab_size)
        old_policy = make_policy(202, cls.vocab_size)
        cls.ref_policy = make_policy(303, cls.vocab_size)
        with torch.no_grad():
            cls.old_log_probs = full_sequence_log_probs(old_policy, cls.input_ids)
            cls.ref_log_probs = full_sequence_log_probs(cls.ref_policy, cls.input_ids)

        cls.baseline_loss = reference_full_batch_loss(
            cls.policy,
            cls.input_ids,
            cls.response_mask,
            cls.group_ids,
            cls.rewards,
            cls.old_log_probs,
            cls.ref_log_probs,
            cls.config,
        )
        cls.baseline_loss.backward()
        cls.baseline_gradients = gradient_snapshot(cls.policy)
        cls.policy.zero_grad(set_to_none=True)

    def test_group_advantages_zero_variance_and_global_merge(self) -> None:
        global_advantage = compute_group_advantages(
            self.group_ids, self.rewards, self.config.advantage_epsilon
        )
        zero_rows = [
            index
            for index, group_id in enumerate(self.group_ids)
            if group_id == "zero-variance"
        ]
        self.assertTrue(zero_rows)
        self.assertTrue(
            torch.all(global_advantage.values[torch.tensor(zero_rows)] == 0.0)
        )
        for stats in global_advantage.statistics.values():
            self.assertGreaterEqual(stats.count, 1)

    def test_alignment_for_one_to_eight_replicas(self) -> None:
        for replica_count in range(1, 9):
            with self.subTest(replica_count=replica_count):
                self.policy.zero_grad(set_to_none=True)
                shards = make_scattered_shards(
                    self.input_ids,
                    self.rewards,
                    self.response_mask,
                    self.group_ids,
                    self.old_log_probs,
                    self.ref_log_probs,
                    replica_count,
                    self.vocab_size,
                    chunk_size=7,
                )
                result = cross_replica_grpo_loss(
                    shards, policy=self.policy, config=self.config
                )
                self.assertTrue(torch.isfinite(result.loss))
                self.assertGreater(result.valid_tokens, 0)

                torch.testing.assert_close(
                    result.loss,
                    self.baseline_loss.detach(),
                    rtol=1e-10,
                    atol=1e-10,
                    msg=f"loss mismatch at {replica_count} replicas: "
                    f"{result.loss.item()} vs {self.baseline_loss.item()}",
                )
                result.loss.backward()
                distributed_gradients = gradient_snapshot(self.policy)
                self.assertEqual(
                    set(self.baseline_gradients), set(distributed_gradients)
                )
                for name, baseline_gradient in self.baseline_gradients.items():
                    torch.testing.assert_close(
                        distributed_gradients[name],
                        baseline_gradient,
                        rtol=1e-10,
                        atol=1e-10,
                        msg=f"gradient mismatch for {name} at {replica_count} replicas",
                    )

    def test_reversed_shard_order_still_aligns(self) -> None:
        self.policy.zero_grad(set_to_none=True)
        shards = make_scattered_shards(
            self.input_ids,
            self.rewards,
            self.response_mask,
            self.group_ids,
            self.old_log_probs,
            self.ref_log_probs,
            replica_count=4,
            vocab_size=self.vocab_size,
        )
        result = cross_replica_grpo_loss(
            list(reversed(shards)), policy=self.policy, config=self.config
        )
        torch.testing.assert_close(
            result.loss, self.baseline_loss.detach(), rtol=1e-10, atol=1e-10
        )
        result.loss.backward()
        for name, baseline_gradient in self.baseline_gradients.items():
            torch.testing.assert_close(
                gradient_snapshot(self.policy)[name],
                baseline_gradient,
                rtol=1e-10,
                atol=1e-10,
            )

    def test_chunked_reference_policy_path_matches_precomputed_ref(self) -> None:
        self.policy.zero_grad(set_to_none=True)
        shards = make_scattered_shards(
            self.input_ids,
            self.rewards,
            self.response_mask,
            self.group_ids,
            self.old_log_probs,
            None,
            replica_count=3,
            vocab_size=self.vocab_size,
            chunk_size=5,
        )
        result = cross_replica_grpo_loss(
            shards,
            policy=self.policy,
            ref_policy=self.ref_policy,
            config=self.config,
        )
        torch.testing.assert_close(
            result.loss, self.baseline_loss.detach(), rtol=1e-10, atol=1e-10
        )
        result.loss.backward()
        distributed_gradients = gradient_snapshot(self.policy)
        for name, baseline_gradient in self.baseline_gradients.items():
            torch.testing.assert_close(
                distributed_gradients[name],
                baseline_gradient,
                rtol=1e-10,
                atol=1e-10,
                msg=f"chunked ref gradient mismatch for {name}",
            )

    def test_independent_replica_models_gradients_sum_to_baseline(self) -> None:
        self.policy.zero_grad(set_to_none=True)
        replica_models = [copy.deepcopy(self.policy) for _ in range(4)]
        for replica_model in replica_models:
            replica_model.zero_grad(set_to_none=True)

        shards = make_scattered_shards(
            self.input_ids,
            self.rewards,
            self.response_mask,
            self.group_ids,
            self.old_log_probs,
            self.ref_log_probs,
            replica_count=4,
            vocab_size=self.vocab_size,
            chunk_size=6,
        )
        for shard, replica_model in zip(shards, replica_models):
            shard.policy = replica_model

        result = cross_replica_grpo_loss(shards, config=self.config)
        torch.testing.assert_close(
            result.loss, self.baseline_loss.detach(), rtol=1e-10, atol=1e-10
        )
        result.loss.backward()
        merged_gradients = aggregate_replica_gradients(
            replica_models, reduction="sum"
        )
        for name, baseline_gradient in self.baseline_gradients.items():
            torch.testing.assert_close(
                merged_gradients[name],
                baseline_gradient,
                rtol=1e-10,
                atol=1e-10,
                msg=f"summed replica gradient mismatch for {name}",
            )

    def test_empty_valid_token_replica_and_zero_variance_group(self) -> None:
        batch_size, seq_len, vocab_size = 8, 8, 17
        generator = torch.Generator().manual_seed(991)
        input_ids = torch.randint(0, vocab_size, (batch_size, seq_len), generator=generator)
        mask = torch.ones(batch_size, seq_len - 1, dtype=torch.bool)
        mask[3].zero_()  # Singleton replica 3 for eight replicas: empty mask.
        group_ids = ["same"] * 3 + ["g1", "g1", "g2", "g2", "g3"]
        rewards = torch.tensor([0.7, 0.7, 0.7, 0.0, 1.0, -1.0, 2.0, 0.5], dtype=torch.float64)

        policy = make_policy(909, vocab_size, hidden_size=8)
        old_policy = make_policy(919, vocab_size, hidden_size=8)
        ref_policy = make_policy(929, vocab_size, hidden_size=8)
        with torch.no_grad():
            old_log_probs = full_sequence_log_probs(old_policy, input_ids)
            ref_log_probs = full_sequence_log_probs(ref_policy, input_ids)

        config = GRPOConfig(vocab_chunk_size=5, kl_coef=0.02, advantage_epsilon=1e-8)
        baseline = reference_full_batch_loss(
            policy,
            input_ids,
            mask,
            group_ids,
            rewards,
            old_log_probs,
            ref_log_probs,
            config,
        )
        baseline.backward()
        baseline_gradients = gradient_snapshot(policy)
        policy.zero_grad(set_to_none=True)

        shards = make_scattered_shards(
            input_ids,
            rewards,
            mask,
            group_ids,
            old_log_probs,
            ref_log_probs,
            replica_count=8,
            vocab_size=vocab_size,
            chunk_size=5,
        )
        self.assertEqual(len(shards), 8)
        empty_shard = shards[3]
        self.assertEqual(int(empty_shard.response_mask.sum().item()), 0)

        result = cross_replica_grpo_loss(shards, policy=policy, config=config)
        self.assertTrue(torch.isfinite(result.loss))
        same_group_advantage = result.advantages[
            torch.tensor([i for i, gid in enumerate(result.group_ids) if gid == "same"])
        ]
        self.assertTrue(torch.all(same_group_advantage == 0.0))
        torch.testing.assert_close(result.loss, baseline.detach(), rtol=1e-10, atol=1e-10)
        result.loss.backward()
        distributed_gradients = gradient_snapshot(policy)
        for name, baseline_gradient in baseline_gradients.items():
            torch.testing.assert_close(
                distributed_gradients[name],
                baseline_gradient,
                rtol=1e-10,
                atol=1e-10,
                msg=f"empty-shard gradient mismatch for {name}",
            )


if __name__ == "__main__":
    unittest.main(verbosity=2)
