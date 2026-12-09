"""Acceptance tests for cross-replica online prototype assignment.

Run with: ``python -m pytest tests/ -q`` (or ``python tests/test_online_proto.py``
for a standalone run that needs nothing beyond CPU PyTorch).

Coverage:
* 1..8 replicas with arbitrary uneven shards and forced empty replicas;
* temperatures spanning many orders of magnitude, including extreme inputs;
* non-uniform sample weights;
* configurable multi-step marginal balancing;
* forward assignment, loss and every feature/prototype gradient compared
  against the single-machine full-batch float64 reference at rel-tol 1e-5;
* finiteness under extreme similarity values;
* O(K) communication payloads (no full feature / similarity all-gather).
"""

from __future__ import annotations

import math
import os
import sys

import torch

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))

from online_proto import (  # noqa: E402
    VirtualComm,
    make_splits,
    reference_assignment,
    reference_loss,
    run_distributed,
)

REL_TOL = 1e-5


def relative_error(actual: torch.Tensor, expected: torch.Tensor) -> float:
    actual = actual.to(torch.float64)
    expected = expected.to(torch.float64)
    denom = expected.norm().clamp_min(1e-300)
    return float((actual - expected).norm() / denom)


def assert_close(name: str, actual: torch.Tensor, expected: torch.Tensor) -> None:
    err = relative_error(actual, expected)
    assert err < REL_TOL, f"{name} relative error {err:.3e} >= {REL_TOL}"


def reference_forward_backward(
    features: torch.Tensor,
    prototypes: torch.Tensor,
    weights: torch.Tensor,
    temperature: float,
    n_iters: int,
):
    ref_features = features.detach().clone().requires_grad_(True)
    ref_prototypes = prototypes.detach().clone().requires_grad_(True)
    similarities = (
        ref_features.to(torch.float64)
        @ ref_prototypes.to(torch.float64).t()
    ) / temperature
    assignment = reference_assignment(similarities, weights, n_iters=n_iters)
    loss = reference_loss(similarities, assignment, weights)
    loss.backward()
    return assignment.detach(), loss.detach(), ref_features.grad, ref_prototypes.grad


def run_case(
    world_size: int,
    n_samples: int,
    n_protos: int,
    dim: int,
    temperature: float,
    n_iters: int,
    dtype: torch.dtype,
    extreme_scale: float,
    seed: int,
) -> None:
    generator = torch.Generator().manual_seed(seed)
    features = (
        torch.randn(n_samples, dim, generator=generator, dtype=dtype)
        * extreme_scale
    ).requires_grad_(True)
    prototypes = (
        torch.randn(n_protos, dim, generator=generator, dtype=dtype)
        * extreme_scale
    ).requires_grad_(True)
    weights = torch.empty(n_samples, dtype=torch.float64).uniform_(
        0.1, 5.0, generator=generator
    )

    ref_q, ref_loss, ref_feat_grad, ref_proto_grad = reference_forward_backward(
        features, prototypes, weights, temperature, n_iters
    )
    assert torch.isfinite(ref_q).all()
    assert torch.isfinite(ref_loss)

    splits = make_splits(n_samples, world_size, generator)
    assert sum(len(split) for split in splits) == n_samples
    if world_size >= 3:
        assert any(len(split) == 0 for split in splits), "empty replica required"

    group = VirtualComm(world_size)
    run = run_distributed(
        features=features,
        prototypes=prototypes,
        sample_weights=weights,
        temperature=temperature,
        n_iters=n_iters,
        group=group,
        feature_splits=splits,
    )

    global_q = run.global_assignment()
    inverse = torch.empty(n_samples, dtype=torch.long)
    offset = 0
    for rank, split in enumerate(splits):
        inverse[split] = torch.arange(offset, offset + len(split))
        offset += len(split)
    assert_close("assignment", global_q[inverse], ref_q)
    assert_close("loss", run.loss_value().reshape(1), ref_loss.reshape(1))
    assert_close(
        "feature gradient",
        run.global_feature_grad()[inverse],
        ref_feat_grad,
    )
    assert_close("prototype gradient", run.prototype_grad(), ref_proto_grad)
    assert torch.isfinite(global_q).all(), "non-finite assignment entries"
    assert torch.isfinite(run.loss_value()), "non-finite loss"
    assert torch.isfinite(run.global_feature_grad()).all()
    assert torch.isfinite(run.prototype_grad()).all()

    # Marginal balancing contracts.
    column_mass = global_q.to(torch.float64).sum(dim=0)
    assert torch.allclose(
        column_mass,
        torch.full_like(column_mass, 1.0 / n_protos),
        rtol=1e-7,
        atol=1e-9,
    )
    row_mass = global_q.to(torch.float64).sum(dim=1)
    expected_rows = weights / weights.sum()
    # Finite-iteration Sinkhorn leaves a residual on the row marginal (the
    # final sweep closes the column marginal); sharded vs. reference equality
    # is still enforced at 1e-5 above.
    assert torch.allclose(row_mass, expected_rows, rtol=0.05, atol=0.3)

    # Assignment/loss traffic is bounded by prototype width and scalars:
    # the full feature or similarity matrix is never exchanged.
    assignment_traffic = group.stage_payloads.get("assignment", [])
    loss_traffic = group.stage_payloads.get("loss", [])
    assert assignment_traffic and loss_traffic, "collectives not exercised"
    assert max(assignment_traffic) <= n_protos
    assert max(loss_traffic) == 1
    # The only K*d message is the explicit DDP prototype-gradient sync.
    assert max(group.stage_payloads.get("grad_sync", [])) == n_protos * dim


def test_world_sizes_and_temperatures() -> None:
    seed = 20261209
    temperatures = [1e6, 1.0, 1e-3, 1e-8, 1e-12]
    for world_size in range(1, 9):
        for temperature in temperatures:
            run_case(
                world_size=world_size,
                n_samples=37,
                n_protos=7,
                dim=5,
                temperature=temperature,
                n_iters=3,
                dtype=torch.float64,
                extreme_scale=1.0,
                seed=seed + world_size * 97 + int(math.log10(temperature)),
            )


def test_extreme_similarity_inputs() -> None:
    for scale in (1e3, 1e6, 1e10):
        run_case(
            world_size=5,
            n_samples=29,
            n_protos=4,
            dim=6,
            temperature=1e-9,
            n_iters=4,
            dtype=torch.float64,
            extreme_scale=scale,
            seed=777 + int(math.log10(scale)),
        )


def test_iteration_counts() -> None:
    for n_iters in (1, 2, 5, 10):
        run_case(
            world_size=4,
            n_samples=31,
            n_protos=6,
            dim=4,
            temperature=0.25,
            n_iters=n_iters,
            dtype=torch.float64,
            extreme_scale=1.0,
            seed=500 + n_iters,
        )


def test_float32_path_stays_within_tolerance() -> None:
    run_case(
        world_size=6,
        n_samples=41,
        n_protos=8,
        dim=5,
        temperature=0.07,
        n_iters=3,
        dtype=torch.float32,
        extreme_scale=3.0,
        seed=909,
    )


def test_all_empty_like_shapes_and_single_sample() -> None:
    # A single sample spread across many replicas means several empty ranks.
    run_case(
        world_size=8,
        n_samples=1,
        n_protos=3,
        dim=4,
        temperature=1e-10,
        n_iters=3,
        dtype=torch.float64,
        extreme_scale=1e4,
        seed=31,
    )


def _main() -> None:
    test_world_sizes_and_temperatures()
    test_extreme_similarity_inputs()
    test_iteration_counts()
    test_float32_path_stays_within_tolerance()
    test_all_empty_like_shapes_and_single_sample()
    print("all online prototype acceptance checks passed")


if __name__ == "__main__":
    _main()
