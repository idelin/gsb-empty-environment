"""Differentiable cross-replica Sinkhorn marginal balancing (log domain).

Given replica-local feature matrix ``F_r`` (``n_r x d``) and a shared
prototype bank ``C`` (``K x d``), the online assignment is the doubly
balanced soft clustering matrix of the similarities
``S = F_r @ C.T / epsilon``:

* row marginals follow the (possibly non-uniform) sample weights;
* column marginals are forced to the uniform prototype budget ``1 / K``;
* empty replicas simply contribute empty marginals and zero loss.

The whole balancing runs in log space with log-sum-exp reductions.  At very
low temperatures the product-domain form produces ``Inf * 0 = NaN`` because
row/column rescaling factors overflow while individual kernel entries
underflow; the log-domain form keeps every finite quantity bounded, so
arbitrarily small temperatures and extreme similarity scales stay finite.

Every global normalization factor is computed by all-reducing a prototype-
width marginal (or a scalar) only.  The global ``N x K`` assignment matrix is
never materialized on any rank.
"""

from __future__ import annotations

import math

import torch

from .comm import VirtualComm


def all_reduce_max(group: VirtualComm, values: torch.Tensor) -> torch.Tensor:
    """Global maximum over scalars/vectors without sharing sample data."""
    return group.all_reduce_max(values)


def local_similarity(
    features: torch.Tensor,
    prototypes: torch.Tensor,
    temperature: float,
) -> torch.Tensor:
    """Local ``n_r x K`` similarity matrix (no cross-replica traffic)."""
    if features.dim() != 2 or prototypes.dim() != 2:
        raise ValueError("features must be (n_r, d) and prototypes (K, d)")
    if features.shape[1] != prototypes.shape[1]:
        raise ValueError("feature and prototype dimensions do not match")
    if not (temperature > 0) or temperature != temperature:
        raise ValueError("temperature must be a finite positive number")
    feat = features.to(torch.float64)
    proto = prototypes.to(torch.float64)
    return (feat @ proto.t()) / float(temperature)


def online_proto_assignment(
    similarities: torch.Tensor,
    sample_weights: torch.Tensor,
    group: VirtualComm,
    n_iters: int = 3,
) -> torch.Tensor:
    """Balanced soft assignment for one replica.

    Parameters
    ----------
    similarities:
        Local ``(n_r, K)`` similarity / temperature matrix.  Empty replicas
        pass a ``(0, K)`` tensor.
    sample_weights:
        Local ``(n_r,)`` non-negative sample weights.  The global row budget
        of sample ``i`` is ``w_i / sum_all w``.
    group:
        :class:`VirtualComm` connecting every replica.
    n_iters:
        Number of alternating row/column marginal balancing sweeps; must be
        a positive integer and is configurable for multi-step schedules.

    Returns
    -------
    torch.Tensor
        Local slice ``Q_r`` of the global doubly balanced assignment.  It is
        fully differentiable: gradients flow through every global
        normalization all-reduce, so the cross-replica coupling terms are
        retained instead of being truncated.
    """
    if not isinstance(n_iters, int) or n_iters < 1:
        raise ValueError("n_iters must be a positive integer")
    if similarities.dim() != 2:
        raise ValueError("similarities must be a 2-D (n_r, K) tensor")
    n_local, k = similarities.shape
    if sample_weights.shape != (n_local,):
        raise ValueError("sample_weights must have shape (n_r,)")
    if torch.any(sample_weights <= 0):
        raise ValueError(
            "sample_weights must be strictly positive; zero-weight samples "
            "have no defined log-domain row budget"
        )

    log_work = similarities.to(torch.float64)
    weights = sample_weights.to(torch.float64)
    group.mark_stage("assignment")

    # Global max shift: only a scalar is exchanged.
    if n_local:
        local_max = log_work.detach().max()
    else:
        local_max = torch.full((), -torch.inf, dtype=torch.float64)
    global_max = group.all_reduce_max(local_max)
    if not torch.isfinite(global_max):
        global_max = torch.zeros((), dtype=torch.float64)
    shifted = log_work - global_max

    # log(sum_all exp(shifted)) via local positive contributions and one
    # scalar all-reduce.  exp arguments are always <= 0, so nothing overflows.
    local_mass = torch.exp(shifted).sum()
    global_mass = group.all_reduce_sum(local_mass.reshape(1)).squeeze(0)
    log_q = shifted - torch.log(global_mass)

    global_weight = group.all_reduce_sum(weights.sum().reshape(1)).squeeze(0)
    log_row_budget = torch.log(weights) - torch.log(global_weight)
    log_column_budget = torch.full(
        (k,), -math.log(k), dtype=torch.float64, device=log_q.device
    )

    for _ in range(n_iters):
        # Row step: log Q <- log Q + log(row_budget) - LSE_rows(log Q).
        if n_local:
            row_lse = torch.logsumexp(log_q, dim=1)
            log_q = log_q + (log_row_budget - row_lse).unsqueeze(1)

        # Column step over the global assignment.  Each rank contributes a
        # K-vector of local LSE terms; only marginal vectors cross replicas.
        if n_local:
            local_column_lse = torch.logsumexp(log_q, dim=0)
        else:
            local_column_lse = torch.full(
                (k,), -torch.inf, dtype=torch.float64
            )
        global_column_lse = torch.log(
            group.all_reduce_sum(torch.exp(local_column_lse))
        )
        log_q = log_q + (
            log_column_budget - global_column_lse
        ).unsqueeze(0)

    q = torch.exp(log_q)
    if similarities.dtype != torch.float64:
        q = q.to(similarities.dtype)
    return q


def cross_replica_loss(
    similarities: torch.Tensor,
    assignment: torch.Tensor,
    sample_weights: torch.Tensor,
    group: VirtualComm,
) -> torch.Tensor:
    """Weighted cross-clustering (cross-entropy) loss.

    ``loss = - sum_r sum_i w_i/W * sum_k Q_ik log_softmax(S)_ik`` evaluated
    as a global mean through scalar all-reduces, so no replica ever sees
    another replica's samples or similarity rows.
    """
    n_local = similarities.shape[0]
    weights = sample_weights.to(torch.float64)
    work = similarities.to(torch.float64)
    target = assignment.to(torch.float64)
    group.mark_stage("loss")

    global_weight = group.all_reduce_sum(weights.sum().reshape(1)).squeeze(0)

    if n_local:
        log_probs = torch.log_softmax(work, dim=1)
        local_loss = -(weights * (target * log_probs).sum(dim=1)).sum()
        local_denom = weights.sum()
    else:
        # Keep the autograd graph connected on empty replicas so backward
        # still participates in the matching collective sequence.
        zero = (work * target).sum()
        local_loss = zero
        local_denom = torch.zeros((), dtype=torch.float64)

    global_loss = group.all_reduce_sum(local_loss.reshape(1)).squeeze(0)
    global_denom = group.all_reduce_sum(local_denom.reshape(1)).squeeze(0)
    loss = global_loss / global_denom
    if similarities.dtype != torch.float64:
        loss = loss.to(similarities.dtype)
    return loss
