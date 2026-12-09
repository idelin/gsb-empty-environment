"""Single-machine unsharded double precision reference implementation.

This module deliberately uses a straight, sharding-unaware code path: one
forward over the full batch, one mean over the global valid pair count.  The
sharded coordinator must reproduce its loss and every gradient within the
acceptance tolerance.
"""

from __future__ import annotations

from dataclasses import dataclass

import torch

from .data import PreferenceBatch
from .loss import dpo_pair_loss, response_logp_stats
from .model import PolicyLM


@dataclass
class ReferenceResult:
    loss: float
    gradients: dict[str, torch.Tensor]
    hidden_grads: dict[str, torch.Tensor]
    hidden_keys: dict[str, torch.Tensor]
    pair_loss: torch.Tensor
    margin: torch.Tensor
    valid_mask: torch.Tensor


def run_unsharded_reference(
    policy: PolicyLM,
    reference: PolicyLM,
    batch: PreferenceBatch,
    *,
    beta: float = 0.1,
    length_normalized: bool = False,
) -> ReferenceResult:
    """Compute the unsharded mean DPO loss and all parameter gradients."""
    policy.zero_grad(set_to_none=True)

    chosen = response_logp_stats(policy, reference, batch.chosen_ids, batch.chosen_mask)
    rejected = response_logp_stats(policy, reference, batch.rejected_ids, batch.rejected_mask)
    pair_loss, margin = dpo_pair_loss(
        chosen, rejected, beta=beta, length_normalized=length_normalized
    )

    valid_mask = batch.valid_pair_mask()
    num_valid = int(valid_mask.sum().item())
    if num_valid == 0:
        raise ValueError("the reference batch contains no valid preference pair")
    loss = pair_loss.sum() / float(num_valid)
    loss.backward()

    gradients = {
        name: param.grad.detach().clone()
        for name, param in policy.named_parameters()
        if param.grad is not None
    }
    hidden_grads = {
        "chosen": chosen.valid_embeds.grad.detach().clone(),
        "rejected": rejected.valid_embeds.grad.detach().clone(),
    }
    hidden_keys = {
        "chosen": chosen.valid_keys.detach().clone(),
        "rejected": rejected.valid_keys.detach().clone(),
    }
    policy.zero_grad(set_to_none=True)
    return ReferenceResult(
        loss=float(loss.detach()),
        gradients=gradients,
        hidden_grads=hidden_grads,
        hidden_keys=hidden_keys,
        pair_loss=pair_loss.detach(),
        margin=margin.detach(),
        valid_mask=valid_mask,
    )
