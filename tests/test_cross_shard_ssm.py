import math
import random
from typing import Sequence

import pytest
import torch
import torch.nn.functional as F

from cross_shard_ssm import (
    CrossShardSelectiveSSM,
    MicroBatchGradientAccumulator,
    build_shard_plan,
    cross_shard_scan,
    cross_shard_state_scan,
    scan_shard,
)


TOLERANCE = 2.0e-5


def _error_metrics(actual: torch.Tensor, expected: torch.Tensor) -> tuple[float, float]:
    actual = actual.detach()
    expected = expected.detach()
    absolute = (actual - expected).abs()
    max_abs = float(absolute.max().item())
    scale = torch.maximum(actual.abs(), expected.abs()).clamp_min(1.0e-12)
    max_rel = float((absolute / scale).max().item())
    return max_abs, max_rel


def _assert_close_enough(
    actual: torch.Tensor,
    expected: torch.Tensor,
    label: str,
    tolerance: float = TOLERANCE,
) -> None:
    assert torch.isfinite(actual).all(), f"{label}: non-finite candidate values"
    assert torch.isfinite(expected).all(), f"{label}: non-finite reference values"
    max_abs, max_rel = _error_metrics(actual, expected)
    assert max_abs <= tolerance, f"{label}: max abs error {max_abs:.3e} > {tolerance:.3e}"
    assert max_rel <= tolerance, f"{label}: max rel error {max_rel:.3e} > {tolerance:.3e}"


def _reference_selective(
    x: torch.Tensor,
    delta_raw: torch.Tensor,
    a_log: torch.Tensor,
    B: torch.Tensor,
    C: torch.Tensor,
    gate_raw: torch.Tensor,
    D: torch.Tensor,
    dt_bias: torch.Tensor,
    sample_lengths: Sequence[int],
) -> tuple[torch.Tensor, torch.Tensor]:
    total, d_model = x.shape
    d_state = a_log.shape[1]

    dt = F.softplus(delta_raw + dt_bias)
    a_base = -torch.exp(a_log)
    log_decay = torch.clamp(dt.unsqueeze(-1) * a_base.unsqueeze(0), max=0.0)
    decay = torch.exp(log_decay)
    drive = dt.unsqueeze(-1) * B.unsqueeze(-2) * x.unsqueeze(-1)

    reset_steps = set()
    cursor = 0
    for length in sample_lengths:
        reset_steps.add(cursor)
        cursor += length

    state = torch.zeros(d_model, d_state, dtype=x.dtype, device=x.device)
    outputs = []
    for step in range(total):
        if step in reset_steps:
            state = torch.zeros_like(state)
        state = decay[step] * state + drive[step]
        output = (state * C[step].unsqueeze(0)).sum(dim=-1)
        output = output + D * x[step]
        output = output * F.silu(gate_raw[step])
        outputs.append(output)

    return torch.stack(outputs, dim=0), state


def _make_selective_case(
    sample_lengths: Sequence[int],
    shard_lengths: Sequence[int],
    *,
    dtype: torch.dtype = torch.float64,
    seed: int = 7,
):
    total = sum(sample_lengths)
    assert sum(shard_lengths) == total
    generator = torch.Generator().manual_seed(seed)
    d_model = 4
    d_state = 5

    base = {
        "x": torch.randn(total, d_model, generator=generator, dtype=dtype) * 0.45,
        "delta": torch.randn(total, d_model, generator=generator, dtype=dtype) * 0.65,
        "a_log": torch.log(
            torch.rand(d_model, d_state, generator=generator, dtype=dtype) * 2.0 + 0.25
        ),
        "B": torch.randn(total, d_state, generator=generator, dtype=dtype) * 0.35,
        "C": torch.randn(total, d_state, generator=generator, dtype=dtype) * 0.35,
        "gate": torch.randn(total, d_model, generator=generator, dtype=dtype) * 0.5,
        "D": torch.randn(d_model, generator=generator, dtype=dtype) * 0.15 + 0.08,
        "dt_bias": torch.zeros(d_model, dtype=dtype),
    }
    return base


def _run_selective_comparison(
    sample_lengths: Sequence[int],
    shard_lengths: Sequence[int],
    *,
    dtype: torch.dtype = torch.float64,
    scan_impl: str = "auto",
    block_size: int = 32,
    seed: int = 7,
) -> None:
    base = _make_selective_case(
        sample_lengths, shard_lengths, dtype=dtype, seed=seed
    )

    candidate = {
        name: tensor.detach().clone().requires_grad_(True)
        for name, tensor in base.items()
    }
    reference = {
        name: tensor.detach().clone().requires_grad_(True)
        for name, tensor in base.items()
    }

    result = cross_shard_scan(
        candidate["x"],
        candidate["delta"],
        A_log=candidate["a_log"],
        B=candidate["B"],
        C=candidate["C"],
        gate=candidate["gate"],
        D=candidate["D"],
        dt_bias=candidate["dt_bias"],
        gate_activation="silu",
        sample_lengths=list(sample_lengths),
        shard_lengths=list(shard_lengths),
        time_dim=0,
        scan_impl=scan_impl,
        block_size=block_size,
        precision="auto",
    )

    ref_outputs, ref_state = _reference_selective(
        reference["x"],
        reference["delta"],
        reference["a_log"],
        reference["B"],
        reference["C"],
        reference["gate"],
        reference["D"],
        reference["dt_bias"],
        sample_lengths,
    )

    _assert_close_enough(result.outputs, ref_outputs, "outputs")
    _assert_close_enough(result.final_state, ref_state, "final state")

    candidate_loss = result.outputs.pow(2).mean() + result.final_state.pow(2).mean()
    reference_loss = ref_outputs.pow(2).mean() + ref_state.pow(2).mean()
    names = ["x", "delta", "a_log", "B", "C", "gate", "D", "dt_bias"]
    candidate_grads = torch.autograd.grad(
        candidate_loss, [candidate[name] for name in names]
    )
    reference_grads = torch.autograd.grad(
        reference_loss, [reference[name] for name in names]
    )
    for name, candidate_grad, reference_grad in zip(
        names, candidate_grads, reference_grads
    ):
        assert candidate_grad is not None
        assert reference_grad is not None
        _assert_close_enough(candidate_grad, reference_grad, f"grad_{name}")

    assert all(torch.isfinite(grad).all() for grad in candidate_grads)


UNEVEN_SHARDS = {
    2: [13, 59],
    3: [1, 23, 48],
    4: [1, 7, 24, 40],
    5: [1, 2, 11, 23, 35],
    6: [1, 1, 3, 12, 25, 30],
    7: [1, 1, 2, 4, 13, 20, 31],
    8: [1, 1, 1, 2, 5, 12, 20, 30],
}


@pytest.mark.parametrize("num_shards", list(range(2, 9)))
def test_aligned_reset_boundaries_and_extreme_uneven_shards(num_shards: int) -> None:
    shard_lengths = UNEVEN_SHARDS[num_shards]
    _run_selective_comparison(
        sample_lengths=list(shard_lengths),
        shard_lengths=shard_lengths,
        dtype=torch.float64,
        seed=100 + num_shards,
    )


@pytest.mark.parametrize("num_shards", list(range(2, 9)))
def test_reset_inside_shards_and_random_cuts(num_shards: int) -> None:
    sample_lengths = [10, 20, 30, 12]
    assert sum(sample_lengths) == 72
    rng = random.Random(900 + num_shards)
    cuts = sorted(rng.sample(range(1, 72), num_shards - 1))
    edges = [0, *cuts, 72]
    shard_lengths = [right - left for left, right in zip(edges[:-1], edges[1:])]
    _run_selective_comparison(
        sample_lengths=sample_lengths,
        shard_lengths=shard_lengths,
        dtype=torch.float64,
        seed=200 + num_shards,
    )


@pytest.mark.parametrize("num_shards", list(range(2, 9)))
def test_float32_acceptance_matrix(num_shards: int) -> None:
    shard_lengths = UNEVEN_SHARDS[num_shards]
    _run_selective_comparison(
        sample_lengths=list(shard_lengths),
        shard_lengths=shard_lengths,
        dtype=torch.float32,
        seed=300 + num_shards,
    )


def test_block_tree_matches_serial_on_long_sequence() -> None:
    sample_lengths = [128, 192, 200]
    shard_lengths = [37, 64, 1, 128, 120, 70]
    assert sum(sample_lengths) == sum(shard_lengths) == 520
    _run_selective_comparison(
        sample_lengths=sample_lengths,
        shard_lengths=shard_lengths,
        dtype=torch.float64,
        scan_impl="block_tree",
        block_size=16,
        seed=444,
    )


def test_extreme_decay_and_zero_valid_shard() -> None:
    total = 24
    state_channels = 6
    shard_lengths = [6, 5, 4, 9]
    assert sum(shard_lengths) == total

    extreme_values = torch.tensor(
        [0.0, 1.0e-12, 1.0e-8, 0.5, 1.0 - 1.0e-8, 1.0 - 1.0e-12, 1.0],
        dtype=torch.float64,
    )
    time_index = torch.arange(total)[:, None]
    channel_index = torch.arange(state_channels)[None, :]
    decay_base = extreme_values[(time_index + channel_index) % len(extreme_values)]
    drive_base = torch.randn(total, state_channels, dtype=torch.float64) * 0.12
    readout_base = torch.randn(total, state_channels, dtype=torch.float64) * 0.25
    gate_base = torch.randn(total, dtype=torch.float64) * 0.4

    decay = decay_base.clone().requires_grad_(True)
    drive = drive_base.clone().requires_grad_(True)
    readout = readout_base.clone().requires_grad_(True)
    gate = gate_base.clone().requires_grad_(True)

    valid_mask = torch.ones(total, dtype=torch.bool)
    valid_mask[11:15] = False

    result = cross_shard_state_scan(
        decay,
        drive,
        readout=readout,
        gate=gate,
        shard_lengths=shard_lengths,
        valid_mask=valid_mask,
        scan_impl="block_tree",
        block_size=8,
    )

    ref_decay = decay_base.clone().requires_grad_(True)
    ref_drive = drive_base.clone().requires_grad_(True)
    ref_readout = readout_base.clone().requires_grad_(True)
    ref_gate = gate_base.clone().requires_grad_(True)
    ref_masked_drive = ref_drive * valid_mask.to(torch.float64).unsqueeze(-1)

    reference = cross_shard_state_scan(
        ref_decay,
        ref_masked_drive,
        readout=ref_readout,
        gate=ref_gate,
        shard_lengths=shard_lengths,
        scan_impl="eager_exact",
    )

    _assert_close_enough(result.outputs, reference.outputs, "extreme outputs")
    _assert_close_enough(result.final_state, reference.final_state, "extreme state")

    loss = result.outputs.pow(2).mean() + result.final_state.pow(2).mean()
    ref_loss = reference.outputs.pow(2).mean() + reference.final_state.pow(2).mean()
    grads = torch.autograd.grad(loss, [decay, drive, readout, gate])
    ref_grads = torch.autograd.grad(
        ref_loss, [ref_decay, ref_drive, ref_readout, ref_gate]
    )
    for label, candidate_grad, reference_grad in zip(
        ["decay", "drive", "readout", "gate"], grads, ref_grads
    ):
        _assert_close_enough(candidate_grad, reference_grad, f"extreme grad_{label}")
        assert torch.isfinite(candidate_grad).all()

    assert result.plan.num_shards == 4
    assert len(result.boundary_states) == 4


def test_scan_shard_is_local_and_supports_reset() -> None:
    total = 16
    decay = torch.rand(total, 3, dtype=torch.float64).mul_(0.9).add_(0.05)
    drive = torch.randn(total, 3, dtype=torch.float64)
    result = scan_shard(
        decay,
        drive,
        reset_steps=[0, 7],
        scan_impl="exact",
    )
    reference = cross_shard_state_scan(
        decay.detach().clone().requires_grad_(True),
        drive.detach().clone().requires_grad_(True),
        reset_positions=[0, 7],
        num_shards=1,
        scan_impl="exact",
    )
    _assert_close_enough(result.outputs, reference.outputs, "shard outputs")
    _assert_close_enough(result.final_state, reference.final_state, "shard state")


def test_microbatch_gradient_accumulator() -> None:
    parameter = torch.tensor([1.0], requires_grad=True)
    optimizer = torch.optim.SGD([parameter], lr=0.1)
    accumulator = MicroBatchGradientAccumulator(
        parameters=[parameter], optimizer=optimizer, accumulation_steps=2
    )
    accumulator.zero_grad()
    for target in (2.0, 3.0):
        loss = (parameter - target) ** 2
        accumulator.accumulate(loss)
        accumulator.maybe_step()

    assert accumulator.microbatch_count == 0
    assert math.isclose(float(parameter.item()), 1.3, rel_tol=1.0e-12)


def test_plan_validation_and_zero_length_cut() -> None:
    plan = build_shard_plan(10, shard_lengths=[0, 4, 6], reset_positions=[0])
    assert plan.num_shards == 3
    assert plan.bounds == ((0, 0), (0, 4), (4, 10))
    assert plan.reset_steps == (0,)

    with pytest.raises(ValueError):
        build_shard_plan(10, shard_lengths=[4, 5])


def test_batched_time_dimension_roundtrip() -> None:
    batch, total, d_model, d_state = 2, 12, 3, 4
    x = torch.randn(batch, total, d_model, dtype=torch.float64)
    delta = torch.randn(batch, total, d_model, dtype=torch.float64)
    a_log = torch.rand(d_model, d_state, dtype=torch.float64).log()
    B = torch.randn(batch, total, d_state, dtype=torch.float64)
    C = torch.randn(batch, total, d_state, dtype=torch.float64)
    gate = torch.randn(batch, total, d_model, dtype=torch.float64)
    D = torch.ones(d_model, dtype=torch.float64)

    result = cross_shard_scan(
        x,
        delta,
        A_log=a_log,
        B=B,
        C=C,
        gate=gate,
        D=D,
        gate_activation="silu",
        time_dim=1,
        num_shards=4,
        sample_lengths=[5, 7],
        scan_impl="exact",
    )
    assert result.outputs.shape == (batch, total, d_model)
    assert result.final_state.shape == (batch, d_model, d_state)
    assert torch.isfinite(result.outputs).all()


def test_module_gate_projection_has_finite_gradients() -> None:
    torch.manual_seed(123)
    model = CrossShardSelectiveSSM(
        d_model=4,
        d_state=5,
        num_shards=4,
        block_size=8,
        dtype=torch.float64,
    )
    x = torch.randn(16, 4, dtype=torch.float64, requires_grad=True)
    delta = torch.randn(16, 4, dtype=torch.float64)
    B = torch.randn(16, 5, dtype=torch.float64)
    C = torch.randn(16, 5, dtype=torch.float64)

    outputs, final_state = model(
        x,
        delta,
        B,
        C,
        sample_lengths=[6, 10],
        scan_impl="exact",
        return_result=False,
    )
    loss = outputs.pow(2).mean() + final_state.pow(2).mean()
    loss.backward()

    assert torch.isfinite(outputs).all()
    assert model.gate_proj.weight.grad is not None
    assert model.gate_proj.bias.grad is not None
    assert model.A_log.grad is not None
    assert model.D.grad is not None
    assert model.dt_bias.grad is not None
    assert x.grad is not None
    assert torch.isfinite(model.gate_proj.weight.grad).all()
    assert torch.isfinite(model.A_log.grad).all()
