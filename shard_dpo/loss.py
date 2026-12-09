"""Numerically saturated preference loss and masked log-probability stats.

Two classic failure modes are avoided by construction:

* **Exponential saturation.**  ``-logsigmoid(x)`` is computed as
  ``softplus(-x)``; PyTorch's ``softplus`` switches to the linear asymptotic
  branch for large arguments, so extreme log-likelihood gaps (``|x|`` in the
  thousands) stay finite with no ``exp`` overflow.
* **Local-count bias.**  Length normalization divides each response by its own
  *local* valid token count, but the loss is reduced by the *global* number of
  valid pairs.  No shard is ever allowed to normalize by a local pair count,
  which would make the result depend on the shard topology.
"""

from __future__ import annotations

from dataclasses import dataclass

import torch

from .model import PolicyLM, sequence_logprobs


def stable_logsigmoid_negative(x: torch.Tensor) -> torch.Tensor:
    """Return ``-logsigmoid(x) == softplus(-x)`` without overflow."""
    return torch.nn.functional.softplus(-x)


@dataclass
class ResponseStats:
    """Per-pair statistics for one side (chosen or rejected) of a batch."""

    logp_sum: torch.Tensor  # [B] summed target log-probability, policy
    ref_logp_sum: torch.Tensor  # [B] summed target log-probability, frozen ref
    token_count: torch.Tensor  # [B] valid response tokens
    valid_keys: torch.Tensor  # [K] flattened global position keys
    logits: torch.Tensor  # [K, V] policy logits (autograd-connected)
    valid_embeds: torch.Tensor  # [K, H] policy input hidden states
    full_embeds: torch.Tensor  # [B, T, H] detached lookup for leak checks


def response_logp_stats(
    policy: PolicyLM, reference: PolicyLM, ids: torch.Tensor, mask: torch.Tensor
) -> ResponseStats:
    """Compute policy and frozen-reference log-probs for one response side.

    The reference forward runs under ``no_grad`` and shares exactly the same
    mask as the policy forward, so the frozen reference bias is always folded
    in with local valid-token counts instead of accidentally counting prompt
    or padding positions.
    """
    logp_sum, token_count, valid_keys, logits, valid_embeds, full_embeds = sequence_logprobs(
        policy, ids, mask
    )
    with torch.no_grad():
        ref_logp_sum, _, _, _, _, _ = sequence_logprobs(reference, ids, mask)
    return ResponseStats(
        logp_sum=logp_sum,
        ref_logp_sum=ref_logp_sum,
        token_count=token_count,
        valid_keys=valid_keys,
        logits=logits,
        valid_embeds=valid_embeds,
        full_embeds=full_embeds,
    )


def _normalized_logp(stats: ResponseStats, length_normalized: bool) -> torch.Tensor:
    if not length_normalized:
        return stats.logp_sum
    counts = stats.token_count.to(stats.logp_sum.dtype).clamp_min(1.0)
    return stats.logp_sum / counts


def _normalized_ref(stats: ResponseStats, length_normalized: bool) -> torch.Tensor:
    if not length_normalized:
        return stats.ref_logp_sum
    counts = stats.token_count.to(stats.ref_logp_sum.dtype).clamp_min(1.0)
    return stats.ref_logp_sum / counts


def dpo_pair_loss(
    chosen: ResponseStats,
    rejected: ResponseStats,
    *,
    beta: float = 0.1,
    length_normalized: bool = False,
) -> tuple[torch.Tensor, torch.Tensor]:
    """Per-pair DPO loss and the stable policy margin ``logits``.

    Args:
        chosen: stats for the preferred response side.
        rejected: stats for the dispreferred response side.
        beta: DPO inverse-temperature scaling.
        length_normalized: when true, every response log-probability is divided
            by its own valid token count before the policy/reference margin is
            formed.

    Returns:
        pair_loss: ``[B]`` loss per pair; invalid pairs are exactly zero.
        margin: ``[B]`` policy-vs-reference margin ``beta * (delta_pi - delta_ref)``.
    """
    if beta <= 0.0:
        raise ValueError("beta must be positive")

    policy_chosen = _normalized_logp(chosen, length_normalized)
    policy_rejected = _normalized_logp(rejected, length_normalized)
    ref_chosen = _normalized_ref(chosen, length_normalized)
    ref_rejected = _normalized_ref(rejected, length_normalized)

    delta_pi = policy_chosen - policy_rejected
    delta_ref = ref_chosen - ref_rejected
    margin = beta * (delta_pi - delta_ref)
    valid = (chosen.token_count > 0) & (rejected.token_count > 0)
    # Zero the margin *before* softplus so autograd also receives a zero
    # gradient on invalid rows; torch.where alone would not suppress them.
    safe_margin = torch.where(valid, margin, torch.zeros_like(margin))
    pair_loss = stable_logsigmoid_negative(safe_margin)
    return pair_loss, margin


def mean_over_global_pairs(pair_loss: torch.Tensor, num_global_valid_pairs: int) -> torch.Tensor:
    """Divide a local sum of pair losses by the *global* valid pair count.

    Using the global denominator is what makes arbitrary uneven or empty
    sharding topologies numerically identical to the unsharded reference.
    """
    if num_global_valid_pairs <= 0:
        raise ValueError("the global batch contains no valid preference pair")
    return pair_loss.sum() / float(num_global_valid_pairs)
