"""Numerical and sharding tests for the self-contained CTC module."""

from __future__ import annotations

import sys
from pathlib import Path

import pytest
import torch
import torch.nn.functional as F

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

import distributed_ctc as dc  # noqa: E402


def _make_log_probs(T: int, B: int, C: int, seed: int, dtype: torch.dtype = torch.float32):
    generator = torch.Generator(device="cpu").manual_seed(seed)
    logits = torch.randn(T, B, C, generator=generator, dtype=torch.float32)
    return F.log_softmax(logits, dim=-1).to(dtype).detach()


def _make_targets(
    T: int,
    B: int,
    C: int,
    seed: int,
    max_length: int = 8,
    force_invalid_first: bool = False,
):
    generator = torch.Generator(device="cpu").manual_seed(seed + 1000)
    input_lengths = torch.randint(
        1, T + 1, (B,), generator=generator, dtype=torch.long
    )
    target_lengths = torch.randint(
        0, max_length + 1, (B,), generator=generator, dtype=torch.long
    )
    if force_invalid_first and B > 0:
        input_lengths[0] = min(2, T)
        target_lengths[0] = max_length
    pieces = []
    for length in target_lengths.tolist():
        if length:
            pieces.append(
                torch.randint(
                    1,
                    C,
                    (int(length),),
                    generator=generator,
                    dtype=torch.long,
                )
            )
    targets = torch.cat(pieces) if pieces else torch.empty(0, dtype=torch.long)
    return targets, target_lengths, input_lengths


def _compare_with_pytorch(
    log_probs,
    targets,
    input_lengths,
    target_lengths,
    *,
    atol: float = 1e-5,
    rtol: float = 1e-5,
    shard_sizes=None,
):
    reference_lp = log_probs.detach().clone().requires_grad_(True)
    reference_loss = F.ctc_loss(
        reference_lp,
        targets,
        input_lengths,
        target_lengths,
        blank=0,
        reduction="mean",
        zero_infinity=True,
    )
    reference_loss.backward()

    candidate_lp = log_probs.detach().clone().requires_grad_(True)
    if shard_sizes is None:
        candidate_loss = dc.ctc_loss(
            candidate_lp,
            targets,
            input_lengths,
            target_lengths,
            blank=0,
            reduction="mean",
            zero_infinity=True,
        )
    else:
        candidate_loss = dc.sharded_ctc_loss(
            candidate_lp,
            targets,
            input_lengths,
            target_lengths,
            shard_sizes,
            blank=0,
            reduction="mean",
            zero_infinity=True,
        )
    candidate_loss.backward()

    loss_error = abs(float(candidate_loss.item()) - float(reference_loss.item()))
    gradient_error = float(
        (candidate_lp.grad - reference_lp.grad).abs().max().item()
    )
    assert loss_error <= atol, (
        f"loss error {loss_error} > {atol}: "
        f"candidate={candidate_loss.item()!r} reference={reference_loss.item()!r}"
    )
    assert gradient_error <= atol, (
        f"gradient max error {gradient_error} > {atol}"
    )
    assert torch.isfinite(candidate_loss)
    assert torch.isfinite(candidate_lp.grad).all()
    return candidate_loss, candidate_lp.grad, reference_loss, reference_lp.grad


@pytest.mark.parametrize(
    "seed,T,B,C,max_target",
    [
        (1, 12, 6, 8, 5),
        (2, 24, 13, 12, 9),
        (3, 40, 5, 16, 12),
        (4, 18, 17, 7, 10),
    ],
)
def test_vectorized_ctc_matches_pytorch(seed, T, B, C, max_target):
    log_probs = _make_log_probs(T, B, C, seed)
    targets, target_lengths, input_lengths = _make_targets(
        T,
        B,
        C,
        seed,
        max_length=max_target,
        force_invalid_first=True,
    )
    _compare_with_pytorch(
        log_probs, targets, input_lengths, target_lengths, atol=1e-5
    )


def test_repeated_adjacent_labels_and_short_inputs():
    T, C = 7, 6
    log_probs = _make_log_probs(T, 4, C, 42)
    targets = torch.tensor(
        [1, 1, 2, 2, 1, 3, 3, 4, 5, 5, 1], dtype=torch.long
    )
    target_lengths = torch.tensor([5, 2, 4, 0], dtype=torch.long)
    input_lengths = torch.tensor([7, 1, 3, 7], dtype=torch.long)
    _compare_with_pytorch(
        log_probs, targets, input_lengths, target_lengths, atol=1e-5
    )


def test_invalid_samples_have_exact_zero_loss_and_gradient():
    T, B, C = 5, 5, 8
    log_probs = _make_log_probs(T, B, C, 77)
    targets = torch.tensor(
        [
            1, 2, 3, 4, 5, 6,
            1, 1, 2, 2,
            1, 2,
            3,
            4, 4, 5,
        ],
        dtype=torch.long,
    )
    target_lengths = torch.tensor([6, 4, 2, 1, 3], dtype=torch.long)
    input_lengths = torch.tensor([3, 2, 5, 5, 5], dtype=torch.long)

    candidate_lp = log_probs.detach().clone().requires_grad_(True)
    losses = dc.ctc_loss_per_sample(
        candidate_lp, targets, input_lengths, target_lengths, blank=0
    )
    assert losses.shape == (B,)
    assert float(losses[0].item()) == 0.0
    assert float(losses[1].item()) == 0.0
    assert torch.isfinite(losses).all()

    losses.sum().backward()
    assert candidate_lp.grad is not None
    assert float(candidate_lp.grad[:, 0, :].abs().max().item()) == 0.0
    assert float(candidate_lp.grad[:, 1, :].abs().max().item()) == 0.0
    assert torch.isfinite(candidate_lp.grad).all()
    assert float(candidate_lp.grad[:, 2:, :].abs().max().item()) > 0.0


@pytest.mark.parametrize(
    "shard_sizes",
    [
        [20],
        [1, 19],
        [0, 20],
        [20, 0],
        [0, 1, 0, 1, 18],
        [7, 7, 6],
        [1, 1, 1, 1, 16],
        [3, 0, 5, 0, 7, 5],
    ],
)
def test_arbitrary_uneven_shards_match_full_batch(shard_sizes):
    B = sum(shard_sizes)
    T, C = 22, 11
    log_probs = _make_log_probs(T, B, C, seed=200 + len(shard_sizes))
    targets, target_lengths, input_lengths = _make_targets(
        T, B, C, seed=300 + len(shard_sizes), max_length=10
    )

    full_lp = log_probs.detach().clone().requires_grad_(True)
    full_loss = dc.ctc_loss(
        full_lp, targets, input_lengths, target_lengths, reduction="mean"
    )
    full_loss.backward()

    shard_lp = log_probs.detach().clone().requires_grad_(True)
    shard_loss = dc.sharded_ctc_loss(
        shard_lp,
        targets,
        input_lengths,
        target_lengths,
        shard_sizes,
        reduction="mean",
    )
    shard_loss.backward()

    assert abs(float(shard_loss.item()) - float(full_loss.item())) <= 1e-6
    assert (shard_lp.grad - full_lp.grad).abs().max().item() <= 1e-6
    assert torch.isfinite(shard_lp.grad).all()


def test_empty_valid_shard_reduction_matches_pytorch():
    T, C = 6, 8
    log_probs = _make_log_probs(T, 5, C, seed=909)
    targets = torch.tensor(
        [
            1, 2, 3, 4, 5, 6,
            1, 1, 2, 2,
            1, 2,
            3,
            4, 4, 5,
        ],
        dtype=torch.long,
    )
    target_lengths = torch.tensor([6, 4, 2, 1, 3], dtype=torch.long)
    input_lengths = torch.tensor([3, 2, 6, 6, 6], dtype=torch.long)

    _compare_with_pytorch(
        log_probs,
        targets,
        input_lengths,
        target_lengths,
        atol=1e-5,
        shard_sizes=[2, 3],
    )

    shards = dc.split_ctc_batch(
        log_probs.detach().requires_grad_(True),
        targets,
        input_lengths,
        target_lengths,
        [0, 2, 3],
    )
    loss = dc.ctc_loss_shards(
        [shard[0] for shard in shards],
        [shard[1] for shard in shards],
        [shard[2] for shard in shards],
        [shard[3] for shard in shards],
        reduction="mean",
    )
    loss.backward()
    assert torch.isfinite(loss)


def test_batch_first_layout_and_sum_reduction():
    T, B, C = 10, 4, 7
    log_probs_tbc = _make_log_probs(T, B, C, seed=515)
    targets, target_lengths, input_lengths = _make_targets(
        T, B, C, seed=516, max_length=6
    )
    log_probs_bct = log_probs_tbc.transpose(0, 1).contiguous()

    lp_tbc = log_probs_tbc.detach().clone().requires_grad_(True)
    lp_bct = log_probs_bct.detach().clone().requires_grad_(True)

    loss_tbc = dc.ctc_loss(
        lp_tbc, targets, input_lengths, target_lengths, reduction="sum"
    )
    loss_bct = dc.ctc_loss(
        lp_bct,
        targets,
        input_lengths,
        target_lengths,
        batch_first=True,
        reduction="sum",
    )
    loss_tbc.backward()
    loss_bct.backward()

    assert abs(float(loss_tbc.item()) - float(loss_bct.item())) <= 1e-10
    assert (lp_tbc.grad - lp_bct.grad.transpose(0, 1)).abs().max().item() <= 1e-7


def test_distributed_module_without_process_group_is_weighted_local():
    log_probs = _make_log_probs(12, 6, 9, seed=616)
    targets, target_lengths, input_lengths = _make_targets(
        12, 6, 9, seed=617, max_length=7
    )
    lp_a = log_probs.detach().clone().requires_grad_(True)
    lp_b = log_probs.detach().clone().requires_grad_(True)

    expected = dc.ctc_loss(
        lp_a, targets, input_lengths, target_lengths, reduction="mean"
    )
    actual = dc.DistributedCTCLoss(reduction="mean")(
        lp_b, targets, input_lengths, target_lengths
    )
    expected.backward()
    actual.backward()
    assert abs(float(expected.item()) - float(actual.item())) <= 1e-6
    assert (lp_a.grad - lp_b.grad).abs().max().item() <= 1e-6


def test_normalize_over_valid_option():
    log_probs = _make_log_probs(8, 4, 6, seed=717)
    targets = torch.tensor([1, 2, 3, 4, 1, 2], dtype=torch.long)
    target_lengths = torch.tensor([4, 0, 2, 0], dtype=torch.long)
    input_lengths = torch.tensor([8, 4, 8, 8], dtype=torch.long)

    losses, valid = dc.ctc_loss_per_sample_with_mask(
        log_probs, targets, input_lengths, target_lengths
    )
    valid_count = int(valid.sum().item())
    assert valid_count == 4
    expected = losses.sum() / valid_count
    actual = dc.sharded_ctc_loss(
        log_probs.detach().requires_grad_(True),
        targets,
        input_lengths,
        target_lengths,
        [1, 1, 1, 1],
        normalize_over_valid=True,
    )
    assert abs(float(actual.item()) - float(expected.item())) <= 1e-6


def test_module_source_never_uses_emission_gather():
    source = (ROOT / "distributed_ctc.py").read_text(encoding="utf-8")
    assert "all_gather" not in source
    assert "all_gather_" not in source
    assert "dist.gather" not in source
    assert "torch.cat(list(losses_parts)" in source


def test_compatibility_entry_points():
    import ctc_distributed
    import distributed_ctc_loss
    import solution

    assert ctc_distributed.DistributedCTCLoss is dc.DistributedCTCLoss
    assert solution.DistributedCTC is dc.DistributedCTCLoss
    assert distributed_ctc_loss.DistributedCTCLoss is dc.DistributedCTCLoss
    assert callable(dc.ctc_distributed_loss)
    assert callable(dc.robust_ctc_loss)
