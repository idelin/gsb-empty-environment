from __future__ import annotations

from pathlib import Path

import pytest

torch = pytest.importorskip("torch")
import torch.nn.functional as F  # noqa: E402

from vocab_parallel_loss import (  # noqa: E402
    VocabParallelLoss,
    accumulate_microbatches,
    split_vocab_sizes,
    vocab_parallel_loss,
)


IGNORE_INDEX = -100


def make_case(
    num_shards: int,
    vocab_size: int,
    batch_tokens: int = 8,
    hidden_size: int = 12,
    seed: int = 0,
    dtype: torch.dtype = torch.float64,
    scenario: str = "random",
    label_smoothing: float = 0.1,
    z_loss_weight: float = 1e-4,
):
    generator = torch.Generator(device="cpu").manual_seed(seed)
    hidden = torch.randn(batch_tokens, hidden_size, generator=generator, dtype=dtype)

    if scenario == "extreme":
        magnitudes = torch.logspace(-18.0, 18.0, batch_tokens * hidden_size)
        if dtype == torch.float32:
            magnitudes = magnitudes.to(torch.float32)
        signs = torch.randint(0, 2, (batch_tokens * hidden_size,), generator=generator).to(dtype)
        signs = signs * 2.0 - 1.0
        hidden = (hidden.reshape(-1) * magnitudes.to(dtype) * signs).reshape(
            batch_tokens, hidden_size
        )

    sizes = split_vocab_sizes(vocab_size, num_shards)
    shard_weights = [
        torch.randn(width, hidden_size, generator=generator, dtype=dtype) * 0.35
        for width in sizes
    ]
    targets = torch.randint(0, vocab_size, (batch_tokens,), generator=generator)

    if scenario == "all_ignore":
        targets[:] = IGNORE_INDEX
    elif scenario == "empty_shard":
        targets[:] = torch.randint(0, sizes[0], (batch_tokens,), generator=generator)
    elif scenario == "sparse_ignore":
        ignored = torch.rand(batch_tokens, generator=generator) < 0.25
        targets[ignored] = IGNORE_INDEX

    return {
        "hidden": hidden,
        "weights": shard_weights,
        "targets": targets,
        "sizes": sizes,
        "label_smoothing": label_smoothing,
        "z_loss_weight": z_loss_weight,
    }


def reference_loss_and_grads(case, reduction: str = "mean"):
    hidden = case["hidden"].detach().clone().requires_grad_(True)
    weights = [
        weight.detach().clone().requires_grad_(True) for weight in case["weights"]
    ]
    targets = case["targets"]
    eps = case["label_smoothing"]
    z_weight = case["z_loss_weight"]

    full_weight = torch.cat(weights, dim=0)
    logits = hidden @ full_weight.t()
    log_probabilities = F.log_softmax(logits, dim=-1)
    valid = targets != IGNORE_INDEX
    valid_count = int(valid.sum().item())

    if valid_count == 0:
        loss = torch.zeros((), dtype=hidden.dtype, device=hidden.device)
        hidden_grad = torch.zeros_like(hidden)
        weight_grads = [torch.zeros_like(weight) for weight in weights]
        return loss, hidden_grad, weight_grads

    valid_targets = targets[valid]
    target_log_probs = log_probabilities[valid, valid_targets]
    uniform_log_probs = log_probabilities[valid].mean(dim=-1)
    cross_entropy = -(
        (1.0 - eps) * target_log_probs + eps * uniform_log_probs
    )
    log_partition = torch.logsumexp(logits, dim=-1)
    z_loss = z_weight * log_partition[valid] ** 2
    token_losses = cross_entropy + z_loss

    if reduction == "mean":
        loss = token_losses.mean()
    else:
        loss = token_losses.sum()

    loss.backward()
    return loss.detach(), hidden.grad, [weight.grad for weight in weights]


def split_loss_and_grads(case, reduction: str = "mean"):
    hidden = case["hidden"].detach().clone().requires_grad_(True)
    weights = [
        weight.detach().clone().requires_grad_(True) for weight in case["weights"]
    ]
    loss = vocab_parallel_loss(
        hidden,
        weights,
        case["targets"],
        ignore_index=IGNORE_INDEX,
        label_smoothing=case["label_smoothing"],
        z_loss_weight=case["z_loss_weight"],
        reduction=reduction,
    )
    loss.backward()
    return loss.detach(), hidden.grad, [weight.grad for weight in weights]


def assert_matches_reference(case, reduction: str = "mean", tolerance: float = 1e-5):
    ref_loss, ref_hidden_grad, ref_weight_grads = reference_loss_and_grads(case, reduction)
    got_loss, got_hidden_grad, got_weight_grads = split_loss_and_grads(case, reduction)

    assert torch.isfinite(got_loss).all()
    assert torch.isfinite(got_hidden_grad).all()
    assert all(torch.isfinite(grad).all() for grad in got_weight_grads)

    torch.testing.assert_close(
        got_loss,
        ref_loss,
        rtol=tolerance,
        atol=tolerance,
        msg=lambda message: f"loss mismatch: {message}",
    )
    torch.testing.assert_close(
        got_hidden_grad,
        ref_hidden_grad,
        rtol=tolerance,
        atol=tolerance,
        msg=lambda message: f"hidden grad mismatch: {message}",
    )
    assert len(got_weight_grads) == len(ref_weight_grads)
    for shard_id, (got, ref) in enumerate(zip(got_weight_grads, ref_weight_grads)):
        torch.testing.assert_close(
            got,
            ref,
            rtol=tolerance,
            atol=tolerance,
            msg=lambda message, shard_id=shard_id: f"shard {shard_id} grad mismatch: {message}",
        )


@pytest.mark.parametrize("num_shards", range(2, 9))
@pytest.mark.parametrize("vocab_size", [11, 37, 101])
@pytest.mark.parametrize(
    "scenario",
    ["random", "sparse_ignore", "empty_shard", "all_ignore", "extreme"],
)
def test_all_nonuniform_shards_and_edge_cases(num_shards, vocab_size, scenario):
    scenario_index = [
        "random",
        "sparse_ignore",
        "empty_shard",
        "all_ignore",
        "extreme",
    ].index(scenario)
    case = make_case(
        num_shards=num_shards,
        vocab_size=vocab_size,
        seed=1000 + num_shards * 100 + vocab_size + scenario_index * 37,
        dtype=torch.float64,
        scenario=scenario,
    )
    assert sum(case["sizes"]) == vocab_size
    assert max(case["sizes"]) - min(case["sizes"]) <= 1
    assert_matches_reference(case)


@pytest.mark.parametrize("num_shards", [2, 4, 8])
@pytest.mark.parametrize("scenario", ["random", "extreme", "all_ignore"])
def test_float32_contract(num_shards, scenario):
    case = make_case(
        num_shards=num_shards,
        vocab_size=53,
        batch_tokens=16,
        hidden_size=16,
        seed=2000 + num_shards,
        dtype=torch.float32,
        scenario=scenario,
        label_smoothing=0.1,
        z_loss_weight=1e-4,
    )
    assert_matches_reference(case, tolerance=1e-5)


def test_sum_reduction_matches_unreduced_reference():
    case = make_case(4, 41, seed=42, scenario="sparse_ignore")
    assert_matches_reference(case, reduction="sum", tolerance=1e-10)


def test_zero_smoothing_and_zero_zloss():
    case = make_case(
        5,
        64,
        seed=7,
        label_smoothing=0.0,
        z_loss_weight=0.0,
        scenario="empty_shard",
    )
    assert_matches_reference(case, tolerance=1e-10)


def test_label_smoothing_only_at_one():
    case = make_case(
        3,
        29,
        seed=9,
        label_smoothing=1.0,
        z_loss_weight=0.0,
        scenario="random",
    )
    assert_matches_reference(case, tolerance=1e-10)


def test_module_wrapper_and_parameter_gradients():
    case = make_case(3, 30, seed=11, dtype=torch.float64)
    weights = [torch.nn.Parameter(weight.clone()) for weight in case["weights"]]
    module = VocabParallelLoss(
        weights,
        ignore_index=IGNORE_INDEX,
        label_smoothing=case["label_smoothing"],
        z_loss_weight=case["z_loss_weight"],
    )
    hidden = case["hidden"].clone().requires_grad_(True)
    loss = module(hidden, case["targets"])
    loss.backward()

    ref_loss, ref_hidden_grad, ref_weight_grads = reference_loss_and_grads(case)
    torch.testing.assert_close(loss, ref_loss, rtol=1e-10, atol=1e-10)
    torch.testing.assert_close(hidden.grad, ref_hidden_grad, rtol=1e-10, atol=1e-10)
    for parameter, reference_grad in zip(module.shard_weights, ref_weight_grads):
        torch.testing.assert_close(parameter.grad, reference_grad, rtol=1e-10, atol=1e-10)


def test_linear_module_shards_are_supported():
    torch.manual_seed(321)
    hidden = torch.randn(5, 7, dtype=torch.float64, requires_grad=True)
    linear_shards = [
        torch.nn.Linear(7, width, bias=False, dtype=torch.float64)
        for width in split_vocab_sizes(23, 3)
    ]
    targets = torch.tensor([0, 5, 12, 22, -100], dtype=torch.long)
    loss_fn = VocabParallelLoss(
        linear_shards,
        label_smoothing=0.0,
        z_loss_weight=0.0,
    )
    loss = loss_fn(hidden, targets)
    loss.backward()

    assert torch.isfinite(loss)
    assert torch.isfinite(hidden.grad).all()
    for linear in linear_shards:
        assert linear.weight.grad is not None
        assert torch.isfinite(linear.weight.grad).all()


def test_microbatch_gradient_accumulation_matches_concatenated_reference():
    torch.manual_seed(1234)
    num_shards = 4
    vocab_size = 47
    hidden_size = 10
    sizes = split_vocab_sizes(vocab_size, num_shards)
    shared_weights = [
        torch.randn(width, hidden_size, dtype=torch.float64) * 0.3
        for width in sizes
    ]
    microbatch_specs = [
        (5, 1, 0.2),
        (4, -100, 0.5),
        (6, 2, 0.0),
    ]
    microbatches = []
    all_hidden = []
    all_targets = []
    for micro_id, (tokens, fixed_target, ignore_probability) in enumerate(microbatch_specs):
        hidden = torch.randn(tokens, hidden_size, dtype=torch.float64, generator=torch.Generator().manual_seed(100 + micro_id))
        targets = torch.randint(0, vocab_size, (tokens,), generator=torch.Generator().manual_seed(200 + micro_id))
        ignored = torch.rand(tokens, generator=torch.Generator().manual_seed(300 + micro_id)) < ignore_probability
        targets[ignored] = IGNORE_INDEX
        if fixed_target == -100:
            targets[:] = IGNORE_INDEX
        microbatches.append((hidden, targets))
        all_hidden.append(hidden)
        all_targets.append(targets)

    split_weights = [weight.detach().clone().requires_grad_(True) for weight in shared_weights]
    split_micro_hidden = [
        hidden.detach().clone().requires_grad_(True) for hidden, _ in microbatches
    ]
    split_microbatches = list(zip(split_micro_hidden, [targets for _, targets in microbatches]))
    returned_loss = accumulate_microbatches(
        split_microbatches,
        split_weights,
        ignore_index=IGNORE_INDEX,
        label_smoothing=0.1,
        z_loss_weight=1e-4,
    )

    concatenated_hidden = torch.cat(all_hidden, dim=0)
    concatenated_targets = torch.cat(all_targets, dim=0)
    reference_case = {
        "hidden": concatenated_hidden,
        "weights": shared_weights,
        "targets": concatenated_targets,
        "label_smoothing": 0.1,
        "z_loss_weight": 1e-4,
    }
    ref_loss, ref_hidden_grad, ref_weight_grads = reference_loss_and_grads(reference_case)

    assert abs(returned_loss - float(ref_loss.detach())) < 1e-10
    accumulated_hidden_grad = torch.cat([hidden.grad for hidden in split_micro_hidden], dim=0)
    torch.testing.assert_close(
        accumulated_hidden_grad, ref_hidden_grad, rtol=1e-10, atol=1e-10
    )
    for shard_id, (weight, ref_grad) in enumerate(zip(split_weights, ref_weight_grads)):
        torch.testing.assert_close(weight.grad, ref_grad, rtol=1e-10, atol=1e-10)


def test_invalid_target_and_config_validation():
    case = make_case(2, 8, seed=1)
    case["targets"][0] = 1000
    with pytest.raises(ValueError, match="Target ids"):
        vocab_parallel_loss(
            case["hidden"],
            case["weights"],
            case["targets"],
            label_smoothing=case["label_smoothing"],
            z_loss_weight=case["z_loss_weight"],
        )

    case = make_case(2, 8, seed=2, label_smoothing=1.5)
    with pytest.raises(ValueError, match="label_smoothing"):
        vocab_parallel_loss(
            case["hidden"],
            case["weights"],
            case["targets"],
            label_smoothing=case["label_smoothing"],
            z_loss_weight=case["z_loss_weight"],
        )


def test_core_source_does_not_build_full_vocab_probability():
    source = Path(__file__).resolve().parents[1] / "vocab_parallel_loss" / "core.py"
    text = source.read_text(encoding="utf-8")
    assert "log_softmax" not in text
    assert "torch.cat(" not in text
    assert "F.log_softmax" not in text
