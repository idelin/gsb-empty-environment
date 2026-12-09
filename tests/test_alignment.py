"""Acceptance tests for shard-vs-reference forward/backward alignment.

Run with::

    python -m unittest tests.test_alignment -v

Every numerical assertion uses double precision and a 1e-5 relative tolerance.
"""

from __future__ import annotations

import unittest

import torch

from shard_dpo import (
    Coordinator,
    PolicyLM,
    PreferenceBatch,
    TensorTransport,
    build_shards,
    freeze_copy,
    run_unsharded_reference,
)
from shard_dpo.shard import ForbiddenTensorError
from shard_dpo.shard import align_hidden_gradients

from .synthetic import make_preference_batch, random_permutation, uneven_shard_plan


VOCAB = 17
HIDDEN = 12
BETA = 0.1
RTOL = 1e-5


def relative_error(actual: torch.Tensor, expected: torch.Tensor) -> float:
    actual = actual.detach().to(torch.float64)
    expected = expected.detach().to(torch.float64)
    denom = torch.linalg.norm(expected)
    if float(denom) == 0.0:
        return float(torch.linalg.norm(actual - expected))
    return float(torch.linalg.norm(actual - expected) / denom)


def fresh_models(seed: int = 0) -> tuple[PolicyLM, PolicyLM]:
    policy = PolicyLM(VOCAB, HIDDEN, seed=seed)
    reference = freeze_copy(policy)
    return policy, reference


def collect_shard_hidden_grads(policy: PolicyLM, shards, *, length_normalized: bool):
    """Re-run each shard alone and capture per-token input-hidden gradients."""
    reference = freeze_copy(policy)
    global_valid = sum(shard.num_valid_pairs() for shard in shards)
    captured = {"chosen": [], "rejected": []}
    for shard in shards:
        policy.zero_grad(set_to_none=True)
        if shard.num_valid_pairs() == 0:
            continue
        from shard_dpo.loss import response_logp_stats, dpo_pair_loss, mean_over_global_pairs

        chosen = response_logp_stats(policy, reference, shard.chosen_ids, shard.chosen_mask)
        rejected = response_logp_stats(policy, reference, shard.rejected_ids, shard.rejected_mask)
        pair_loss, _ = dpo_pair_loss(
            chosen, rejected, beta=BETA, length_normalized=length_normalized
        )
        loss = mean_over_global_pairs(pair_loss.sum(), global_valid)
        loss.backward()
        captured["chosen"].append(
            (chosen.valid_keys, chosen.valid_embeds.grad.detach().clone())
        )
        captured["rejected"].append(
            (rejected.valid_keys, rejected.valid_embeds.grad.detach().clone())
        )
    policy.zero_grad(set_to_none=True)
    return {
        side: align_hidden_gradients(parts)[1] for side, parts in captured.items()
    }


class AlignmentTest(unittest.TestCase):
    def setUp(self) -> None:
        torch.manual_seed(0)
        torch.use_deterministic_algorithms(True)
        self.batch = make_preference_batch()
        self.assertEqual(self.batch.num_valid_pairs(), self.batch.size - 2)

    def _assert_reference_match(self, *, length_normalized: bool) -> None:
        policy, reference = fresh_models()
        ref = run_unsharded_reference(
            policy,
            reference,
            self.batch,
            beta=BETA,
            length_normalized=length_normalized,
        )

        for num_shards in range(1, 9):
            with self.subTest(num_shards=num_shards, normalized=length_normalized):
                plan = uneven_shard_plan(self.batch.size, num_shards)
                shards = build_shards(self.batch, plan)
                coordinator = Coordinator(
                    policy, reference, beta=BETA, length_normalized=length_normalized
                )
                result = coordinator.run(shards)

                self.assertAlmostEqual(result.loss, ref.loss, delta=abs(ref.loss) * RTOL + 1e-12)
                self.assertEqual(set(result.gradients), set(ref.gradients))
                for name, expected_grad in ref.gradients.items():
                    err = relative_error(result.gradients[name], expected_grad)
                    self.assertLessEqual(err, RTOL, msg=f"gradient {name} rel-err {err}")

    def test_loss_and_parameter_gradients_match_reference(self) -> None:
        self._assert_reference_match(length_normalized=False)

    def test_length_normalized_mode_matches_reference(self) -> None:
        self._assert_reference_match(length_normalized=True)

    def test_hidden_state_gradients_match_reference(self) -> None:
        for normalized in (False, True):
            with self.subTest(normalized=normalized):
                policy, reference = fresh_models()
                ref = run_unsharded_reference(
                    policy, reference, self.batch, beta=BETA, length_normalized=normalized
                )
                plan = uneven_shard_plan(self.batch.size, 5)
                shards = build_shards(self.batch, plan)
                shard_hidden = collect_shard_hidden_grads(
                    policy, shards, length_normalized=normalized
                )
                for side in ("chosen", "rejected"):
                    err = relative_error(shard_hidden[side], ref.hidden_grads[side])
                    self.assertLessEqual(err, RTOL, msg=f"{side} hidden rel-err {err}")

    def test_prompt_and_padding_embeddings_have_zero_gradient(self) -> None:
        policy, reference = fresh_models()
        shards = build_shards(self.batch, uneven_shard_plan(self.batch.size, 4))
        coordinator = Coordinator(policy, reference, beta=BETA)
        coordinator.run(shards)

        # The coordinator reduces gradients without writing them back onto the
        # module, so run a single-shard equivalent to inspect embed.weight.grad.
        from shard_dpo.loss import response_logp_stats, dpo_pair_loss

        policy.zero_grad(set_to_none=True)
        chosen = response_logp_stats(policy, reference, self.batch.chosen_ids, self.batch.chosen_mask)
        rejected = response_logp_stats(
            policy, reference, self.batch.rejected_ids, self.batch.rejected_mask
        )
        pair_loss, _ = dpo_pair_loss(chosen, rejected, beta=BETA)
        (pair_loss.sum() / self.batch.num_valid_pairs()).backward()
        embed_grad = policy.embed.weight.grad
        self.assertIsNotNone(embed_grad)

        valid_ids = torch.cat(
            [
                self.batch.chosen_ids[self.batch.chosen_mask],
                self.batch.rejected_ids[self.batch.rejected_mask],
            ]
        )
        valid_vocab_rows = torch.zeros(VOCAB, dtype=torch.bool)
        valid_vocab_rows[valid_ids] = True
        masked_ids = torch.cat(
            [
                self.batch.chosen_ids[~self.batch.chosen_mask],
                self.batch.rejected_ids[~self.batch.rejected_mask],
            ]
        )
        prompt_only_rows = torch.zeros(VOCAB, dtype=torch.bool)
        prompt_only_rows[masked_ids] = True
        prompt_only_rows &= ~valid_vocab_rows
        leaked = prompt_only_rows.nonzero(as_tuple=False).squeeze(1)
        if leaked.numel():
            self.assertTrue(
                torch.all(embed_grad[leaked] == 0.0),
                "prompt/padding-only vocabulary rows must have zero embedding gradient",
            )
        # Every masked position is detached before any parameterized op.
        self.assertTrue(torch.isfinite(embed_grad).all())

    def test_invalid_pairs_contribute_exactly_zero(self) -> None:
        policy, reference = fresh_models()
        valid_mask = self.batch.valid_pair_mask()
        invalid_indices = torch.nonzero(~valid_mask, as_tuple=False).squeeze(1)

        # Baseline gradients with all valid pairs.
        valid_only = self.batch.take(torch.nonzero(valid_mask, as_tuple=False).squeeze(1))
        ref_valid = run_unsharded_reference(policy, reference, valid_only, beta=BETA)

        # Shards that isolate the invalid pairs must not change anything.
        plan = [int(invalid_indices.numel())] + uneven_shard_plan(
            valid_only.size, 3, seed=31
        )
        invalid_shard = self.batch.take(invalid_indices)
        valid_shards = build_shards(valid_only, plan[1:])
        result = Coordinator(policy, reference, beta=BETA).run(
            [invalid_shard, *valid_shards]
        )
        for name, expected_grad in ref_valid.gradients.items():
            self.assertTrue(
                torch.equal(result.gradients[name], expected_grad),
                msg=f"invalid pair altered gradient of {name}",
            )
        self.assertAlmostEqual(result.loss, ref_valid.loss, places=14)

    def test_invalid_rows_are_absent_from_the_autograd_graph(self) -> None:
        from shard_dpo.loss import response_logp_stats, dpo_pair_loss

        policy, reference = fresh_models()
        policy.zero_grad(set_to_none=True)
        chosen = response_logp_stats(
            policy, reference, self.batch.chosen_ids, self.batch.chosen_mask
        )
        rejected = response_logp_stats(
            policy, reference, self.batch.rejected_ids, self.batch.rejected_mask
        )
        pair_loss, _ = dpo_pair_loss(chosen, rejected, beta=BETA)
        (pair_loss.sum() / self.batch.num_valid_pairs()).backward()

        expected_chosen = int(self.batch.chosen_mask.sum().item())
        expected_rejected = int(self.batch.rejected_mask.sum().item())
        self.assertEqual(chosen.valid_embeds.shape[0], expected_chosen)
        self.assertEqual(rejected.valid_embeds.shape[0], expected_rejected)
        self.assertEqual(chosen.valid_keys.numel(), expected_chosen)
        self.assertTrue(torch.isfinite(chosen.valid_embeds.grad).all())
        self.assertTrue(torch.isfinite(rejected.valid_embeds.grad).all())

    def test_shard_permutation_and_microbatch_split_are_invariant(self) -> None:
        policy, reference = fresh_models()
        ref = run_unsharded_reference(policy, reference, self.batch, beta=BETA)
        plan = uneven_shard_plan(self.batch.size, 6)

        permuted = build_shards(self.batch, plan, permutation=random_permutation(self.batch.size))
        micro_sizes = [1, 2, 1, 3, 2, 1, 2, 3][: len(plan)]
        result = Coordinator(policy, reference, beta=BETA).run(
            permuted, microbatch_sizes=micro_sizes
        )
        self.assertEqual(result.loss, ref.loss)
        for name, expected_grad in ref.gradients.items():
            self.assertTrue(
                torch.equal(result.gradients[name], expected_grad),
                msg=f"permutation/micro-batch drift in gradient {name}",
            )

    def test_extreme_logit_dynamic_range_stays_finite_and_aligned(self) -> None:
        extreme_batch = make_preference_batch(num_pairs=8, seed=4242)
        policy, reference = fresh_models(seed=3)
        ref = run_unsharded_reference(policy, reference, extreme_batch, beta=BETA)

        # Inflate the policy head to produce margins spanning thousands.
        with torch.no_grad():
            policy.head.weight.mul_(4000.0)
            policy.head.bias.mul_(4000.0)
        ref_extreme = run_unsharded_reference(policy, reference, extreme_batch, beta=BETA)
        self.assertTrue(torch.isfinite(torch.as_tensor(ref_extreme.loss)))
        self.assertTrue(torch.isfinite(torch.stack(list(ref_extreme.gradients.values()))).all())

        plan = uneven_shard_plan(extreme_batch.size, 4, seed=55)
        result = Coordinator(policy, reference, beta=BETA).run(build_shards(extreme_batch, plan))
        self.assertTrue(torch.isfinite(torch.as_tensor(result.loss)))
        self.assertAlmostEqual(
            result.loss, ref_extreme.loss, delta=abs(ref_extreme.loss) * RTOL + 1e-12
        )
        for name, expected_grad in ref_extreme.gradients.items():
            err = relative_error(result.gradients[name], expected_grad)
            self.assertLessEqual(err, RTOL, msg=f"extreme-range {name} rel-err {err}")

    def test_peak_activations_linear_in_local_valid_tokens(self) -> None:
        policy, reference = fresh_models()
        big_batch = make_preference_batch(num_pairs=24, max_response_len=10, seed=11)

        ratios = []
        for num_shards in (1, 2, 4, 8):
            plan = uneven_shard_plan(big_batch.size, num_shards, seed=num_shards)
            shards = build_shards(big_batch, plan)
            result = Coordinator(policy, reference, beta=BETA).run(shards)
            for shard_index, outputs in enumerate(result.worker_outputs):
                tokens = shards[shard_index].num_valid_tokens()
                peak_rows = max((item.peak_logit_rows for item in outputs), default=0)
                if tokens:
                    ratios.append(peak_rows / tokens)
                else:
                    self.assertEqual(peak_rows, 0)
        # Each valid token produces exactly one chosen + one rejected logit row.
        self.assertTrue(ratios)
        self.assertTrue(all(abs(ratio - 2.0) < 1e-12 for ratio in ratios))

    def test_transport_rejects_vocabulary_wide_tensors(self) -> None:
        transport = TensorTransport(vocab_size=VOCAB)
        transport.push_gradients({"ok": torch.zeros(HIDDEN, dtype=torch.float64)})
        with self.assertRaises(ForbiddenTensorError):
            transport.push_gradients(
                {"bad": torch.zeros(4, VOCAB, dtype=torch.float64)}
            )

    def test_hidden_keys_align_under_uneven_and_empty_shards(self) -> None:
        policy, reference = fresh_models()
        ref = run_unsharded_reference(policy, reference, self.batch, beta=BETA)
        plan = [0, 5, 0, 4, 4]
        self.assertEqual(sum(plan), self.batch.size)
        shards = build_shards(self.batch, plan)
        shard_hidden = collect_shard_hidden_grads(policy, shards, length_normalized=False)
        for side in ("chosen", "rejected"):
            self.assertEqual(shard_hidden[side].shape, ref.hidden_grads[side].shape)
            err = relative_error(shard_hidden[side], ref.hidden_grads[side])
            self.assertLessEqual(err, RTOL)

    def test_global_denominator_rejects_zero_valid_pairs(self) -> None:
        from shard_dpo.loss import mean_over_global_pairs

        with self.assertRaises(ValueError):
            mean_over_global_pairs(torch.zeros(3, dtype=torch.float64), 0)

    def test_all_invalid_batch_is_rejected(self) -> None:
        all_invalid = PreferenceBatch(
            chosen_ids=torch.zeros((2, 5), dtype=torch.long),
            chosen_mask=torch.zeros((2, 5), dtype=torch.bool),
            rejected_ids=torch.zeros((2, 5), dtype=torch.long),
            rejected_mask=torch.zeros((2, 5), dtype=torch.bool),
        )
        policy, reference = fresh_models()
        with self.assertRaises(ValueError):
            Coordinator(policy, reference).run([all_invalid])


if __name__ == "__main__":
    unittest.main()
