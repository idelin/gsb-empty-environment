"""Single-machine full-batch double-precision reference implementation.

Executes the same numerically stable log-domain Sinkhorn sequence
(global-max shift, global mass normalization, alternating row/column
balancing via log-sum-exp) as the cross-replica module on the full batch, so
any discrepancy isolates communication/backward handling rather than
algorithmic differences.
"""

from __future__ import annotations

import math

import torch


def reference_assignment(
    similarities: torch.Tensor,
    sample_weights: torch.Tensor,
    n_iters: int = 3,
) -> torch.Tensor:
    """Full-batch balanced assignment in float64."""
    if not isinstance(n_iters, int) or n_iters < 1:
        raise ValueError("n_iters must be a positive integer")
    log_work = similarities.to(torch.float64)
    weights = sample_weights.to(torch.float64)
    _, k = log_work.shape

    shifted = log_work - log_work.detach().max()
    log_q = shifted - torch.log(torch.exp(shifted).sum())

    log_row_budget = torch.log(weights) - torch.log(weights.sum())
    log_column_budget = torch.full(
        (k,), -math.log(k), dtype=torch.float64
    )

    for _ in range(n_iters):
        log_q = log_q + (
            log_row_budget - torch.logsumexp(log_q, dim=1)
        ).unsqueeze(1)
        log_q = log_q + (
            log_column_budget - torch.logsumexp(log_q, dim=0)
        ).unsqueeze(0)
    return torch.exp(log_q)


def reference_loss(
    similarities: torch.Tensor,
    assignment: torch.Tensor,
    sample_weights: torch.Tensor,
) -> torch.Tensor:
    """Full-batch weighted cross-clustering loss in float64."""
    work = similarities.to(torch.float64)
    target = assignment.to(torch.float64)
    weights = sample_weights.to(torch.float64)
    log_probs = torch.log_softmax(work, dim=1)
    per_sample = (target * log_probs).sum(dim=1)
    return -(weights * per_sample).sum() / weights.sum()
