"""Minimal end-to-end usage example (CPU only).

Run with: ``python examples/basic_usage.py``
"""

from __future__ import annotations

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


def main() -> None:
    torch.manual_seed(0)
    world_size = 4
    n_samples, n_protos, dim = 24, 5, 8
    temperature = 0.05
    n_iters = 3

    features = torch.randn(n_samples, dim, dtype=torch.float64, requires_grad=True)
    prototypes = torch.randn(
        n_protos, dim, dtype=torch.float64, requires_grad=True
    )
    weights = torch.empty(n_samples, dtype=torch.float64).uniform_(0.2, 4.0)

    generator = torch.Generator().manual_seed(1)
    splits = make_splits(n_samples, world_size, generator)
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

    similarities = (features @ prototypes.t()) / temperature
    ref_q = reference_assignment(similarities, weights, n_iters=n_iters)
    ref_loss = reference_loss(similarities, ref_q, weights)

    print("shard sizes:", [len(split) for split in splits])
    print("distributed loss:", float(run.loss_value()))
    print("reference loss:  ", float(ref_loss))
    print(
        "largest assignment payload (elements):",
        max(group.stage_payloads["assignment"]),
        "vs. K =",
        n_protos,
    )


if __name__ == "__main__":
    main()
