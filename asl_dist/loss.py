"""Distributed multi-label asymmetric loss (ASL) with probability clipping,
focal reweighting and optional frequency-based class reweighting.

Parity contract
---------------
The scalar returned by :meth:`forward` is the *global* mean over every valid
(unmasked) entry of the global (cross-replica) batch::

    loss = sum_all_ranks(sum of per-entry losses) / sum_all_ranks(valid count)

computed by all-reducing one scalar numerator and one scalar denominator.
Because the denominator is a detached global constant, per-replica gradients
w.r.t. local logits are exactly the single-machine gradients of the global
objective (up to floating-point reduction order, << 1e-6 relative).

Fully-masked or empty shards contribute a zero numerator/denominator and a
zero gradient, so they cannot skew the normalisation. If the global valid
count is zero the loss is defined as ``0`` (with a zero gradient that still
flows through the graph).

Only scalars and per-class ``(C,)`` vectors are ever communicated; labels
and predictions never leave their replica.
"""

from __future__ import annotations

from typing import Optional

import torch
import torch.nn as nn
import torch.nn.functional as F

from . import _dist
from .stats import ClassFrequencyTracker


class AsymmetricMultiLabelLoss(nn.Module):
    """Asymmetric multi-label loss with distributed-exact normalisation.

    Parameters
    ----------
    num_classes:
        Number of label classes ``C``.
    gamma_pos, gamma_neg:
        Asymmetric focusing exponents for positive / negative entries.
    clip:
        Probability margin clipped from the negative branch:
        ``p_neg = max(sigmoid(logits) - clip, 0)``.
    momentum:
        EMA momentum of the internal :class:`ClassFrequencyTracker`.
    use_class_reweight:
        If ``True``, multiply entries of class ``c`` by the tracker's
        normalised inverse-sqrt-frequency weight (detached constant).
    eps:
        Numerical stabiliser for logs / frequency ratios.
    """

    def __init__(
        self,
        num_classes: int,
        gamma_pos: float = 0.0,
        gamma_neg: float = 4.0,
        clip: float = 0.05,
        momentum: float = 0.9,
        use_class_reweight: bool = True,
        eps: float = 1e-8,
    ) -> None:
        super().__init__()
        if not 0.0 <= clip < 1.0:
            raise ValueError("clip must be in [0, 1)")
        self.num_classes = int(num_classes)
        self.gamma_pos = float(gamma_pos)
        self.gamma_neg = float(gamma_neg)
        self.clip = float(clip)
        self.use_class_reweight = bool(use_class_reweight)
        self.eps = float(eps)
        self.tracker = ClassFrequencyTracker(num_classes, momentum=momentum)

    # ------------------------------------------------------------------
    # forward
    # ------------------------------------------------------------------
    def forward(
        self,
        logits: torch.Tensor,
        labels: torch.Tensor,
        mask: Optional[torch.Tensor] = None,
    ) -> torch.Tensor:
        """Compute the distributed-exact global mean loss.

        ``logits`` / ``labels`` are local ``(N, C)`` tensors; ``mask`` is an
        optional boolean ``(N, C)`` tensor (``False`` = missing label). Also
        folds the micro-batch into the tracker's pending statistics.
        """
        if logits.dim() != 2 or logits.size(1) != self.num_classes:
            raise ValueError(
                "logits must have shape (N, %d)" % self.num_classes
            )
        labels = labels.to(dtype=logits.dtype)
        valid = (
            torch.ones_like(labels, dtype=torch.bool)
            if mask is None
            else mask.to(dtype=torch.bool)
        )

        # --- per-entry asymmetric loss (pure local tensor compute) --------
        p = torch.sigmoid(logits)
        p_neg = (p - self.clip).clamp(min=0.0)

        # Positive branch: -log(p) = softplus(-logits) (numerically stable).
        loss_pos = F.softplus(-logits)
        # Negative branch against the clipped probability:
        #   -log(1 - p_neg); constant zero wherever p <= clip (hard clip).
        loss_neg = -torch.log((1.0 - p_neg).clamp(min=self.eps))

        focal_pos = (1.0 - p).pow(self.gamma_pos)
        focal_neg = p_neg.pow(self.gamma_neg)

        entry = labels * focal_pos * loss_pos + (1.0 - labels) * focal_neg * loss_neg

        if self.use_class_reweight:
            entry = entry * self.tracker.reweighting().detach()

        valid_f = valid.to(dtype=entry.dtype)
        # Reduce in float64 so that reduction-order differences between the
        # distributed and single-machine paths stay orders of magnitude
        # below the 1e-6 parity budget even in float32 training.
        local_sum = (entry * valid_f).sum(dtype=torch.float64)
        local_count = valid_f.sum(dtype=torch.float64)

        # Fold this micro-batch into the pending frequency statistics.
        self.accumulate_stats(labels, mask)

        # --- distributed-exact global normalisation -----------------------
        packed = torch.stack([local_sum.detach(), local_count.detach()])
        _dist.all_reduce_sum(packed)
        global_count = packed[1]

        if float(global_count) > 0.0:
            inv_count = 1.0 / float(global_count)
            return (local_sum * inv_count).to(logits.dtype)
        # Every shard is fully masked: differentiable zero.
        return logits.sum() * 0.0

    # ------------------------------------------------------------------
    # statistics lifecycle
    # ------------------------------------------------------------------
    @torch.no_grad()
    def accumulate_stats(
        self,
        labels: torch.Tensor,
        mask: Optional[torch.Tensor] = None,
    ) -> None:
        """Fold a micro-batch into pending statistics (called by forward)."""
        self.tracker.accumulate(labels, mask)

    @torch.no_grad()
    def commit_step(self) -> None:
        """Commit accumulated micro-batch statistics (once per step)."""
        self.tracker.commit()

    # ------------------------------------------------------------------
    # convenience views
    # ------------------------------------------------------------------
    def pos_counts(self) -> torch.Tensor:
        return self.tracker.pos_counts

    def neg_counts(self) -> torch.Tensor:
        return self.tracker.neg_counts
