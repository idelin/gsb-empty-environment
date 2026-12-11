"""Cross-step per-class positive/negative frequency statistics.

The tracker keeps an exponential moving average (EMA) of the number of
valid positive and negative entries per class. Local micro-batch counts are
accumulated into pending buffers during the forward pass and folded into the
EMA exactly once per optimisation step via :meth:`commit`, after a sum
all-reduce across replicas. Because every replica applies the identical
update to identical values, the EMA state stays bit-consistent across ranks
and matches a single-process baseline up to floating-point reduction order.

All statistics are kept in float64 so that long training runs over extreme
long-tail distributions do not drift.
"""

from __future__ import annotations

from typing import Optional

import torch

from . import _dist


class ClassFrequencyTracker:
    """Momentum (EMA) tracker of per-class positive/negative entry counts.

    Parameters
    ----------
    num_classes:
        Number of label classes ``C``.
    momentum:
        EMA momentum in ``[0, 1)``. The committed update is
        ``state = momentum * state + (1 - momentum) * global_batch_counts``.
    """

    def __init__(self, num_classes: int, momentum: float = 0.9) -> None:
        if num_classes <= 0:
            raise ValueError("num_classes must be positive")
        if not 0.0 <= momentum < 1.0:
            raise ValueError("momentum must be in [0, 1)")
        self.num_classes = int(num_classes)
        self.momentum = float(momentum)
        self.pos_counts = torch.zeros(self.num_classes, dtype=torch.float64)
        self.neg_counts = torch.zeros(self.num_classes, dtype=torch.float64)
        self._pending_pos = torch.zeros(self.num_classes, dtype=torch.float64)
        self._pending_neg = torch.zeros(self.num_classes, dtype=torch.float64)
        self._steps = 0

    # ------------------------------------------------------------------
    # accumulation
    # ------------------------------------------------------------------
    @torch.no_grad()
    def accumulate(
        self,
        labels: torch.Tensor,
        mask: Optional[torch.Tensor] = None,
    ) -> None:
        """Fold one local micro-batch into the pending (uncommitted) counts.

        ``labels`` is a ``(N, C)`` float tensor of 0/1 targets; ``mask`` is an
        optional boolean ``(N, C)`` tensor where ``False`` marks missing
        labels. Only valid entries contribute. This is a pure local tensor
        reduction; nothing is communicated here.
        """
        if labels.dim() != 2 or labels.size(1) != self.num_classes:
            raise ValueError(
                "labels must have shape (N, %d)" % self.num_classes
            )
        valid = (
            torch.ones_like(labels, dtype=torch.bool)
            if mask is None
            else mask.to(dtype=torch.bool)
        )
        pos = (labels > 0.5) & valid
        neg = valid & ~pos
        self._pending_pos += pos.sum(dim=0).to(torch.float64)
        self._pending_neg += neg.sum(dim=0).to(torch.float64)

    # ------------------------------------------------------------------
    # commit / sync
    # ------------------------------------------------------------------
    @torch.no_grad()
    def commit(self) -> None:
        """All-reduce pending counts and apply one EMA update.

        Must be called exactly once per optimisation step by every rank
        (collective). Pending accumulators are reset afterwards, so
        micro-batch accumulation never double-counts.
        """
        packed = torch.stack([self._pending_pos, self._pending_neg])
        _dist.all_reduce_sum(packed)
        alpha = 1.0 - self.momentum
        self.pos_counts.mul_(self.momentum).add_(packed[0], alpha=alpha)
        self.neg_counts.mul_(self.momentum).add_(packed[1], alpha=alpha)
        self._pending_pos.zero_()
        self._pending_neg.zero_()
        self._steps += 1

    @torch.no_grad()
    def sync(self, src: int = 0) -> None:
        """Overwrite the local EMA state with rank ``src``'s state."""
        packed = torch.stack([self.pos_counts, self.neg_counts])
        _dist.broadcast(packed, src=src)
        self.pos_counts.copy_(packed[0])
        self.neg_counts.copy_(packed[1])

    # ------------------------------------------------------------------
    # derived quantities
    # ------------------------------------------------------------------
    def total_counts(self) -> torch.Tensor:
        return self.pos_counts + self.neg_counts

    def frequencies(self, eps: float = 1e-12) -> torch.Tensor:
        """Smoothed per-class positive frequency in ``(0, 1)``."""
        return self.pos_counts / (self.total_counts() + eps)

    def reweighting(self, eps: float = 1e-12) -> torch.Tensor:
        """Normalised inverse-sqrt-frequency class weights (float32).

        ``w_c = 1 / sqrt(pos_c + eps)`` rescaled to have unit mean over
        classes. The normaliser is a function of the synchronised EMA state
        only, so every rank computes the identical weights and the
        normalisation cannot be skewed by per-shard imbalance (all-negative
        or fully-masked shards contribute zero counts but the same state).
        """
        inv = 1.0 / torch.sqrt(self.pos_counts + eps)
        return (inv / inv.mean()).to(torch.float32)

    # ------------------------------------------------------------------
    # misc
    # ------------------------------------------------------------------
    @property
    def steps(self) -> int:
        return self._steps

    def state_dict(self) -> dict:
        return {
            "num_classes": self.num_classes,
            "momentum": self.momentum,
            "pos_counts": self.pos_counts.clone(),
            "neg_counts": self.neg_counts.clone(),
            "pending_pos": self._pending_pos.clone(),
            "pending_neg": self._pending_neg.clone(),
            "steps": self._steps,
        }

    def load_state_dict(self, state: dict) -> None:
        if state["num_classes"] != self.num_classes:
            raise ValueError("num_classes mismatch")
        self.momentum = float(state["momentum"])
        self.pos_counts.copy_(state["pos_counts"])
        self.neg_counts.copy_(state["neg_counts"])
        self._pending_pos.copy_(state["pending_pos"])
        self._pending_neg.copy_(state["pending_neg"])
        self._steps = int(state["steps"])

    def extra_repr(self) -> str:  # pragma: no cover - cosmetic
        return "num_classes=%d, momentum=%g, steps=%d" % (
            self.num_classes,
            self.momentum,
            self._steps,
        )
