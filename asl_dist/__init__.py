"""Distributed multi-label asymmetric (ASL-style) loss with cross-step
per-class positive/negative frequency statistics.

CPU-only PyTorch. Designed for exact parity (<= 1e-6 relative error) with a
single-process baseline under arbitrary sharding, extreme long-tail label
distributions, all-negative shards, fully-masked empty shards and multi-step
micro-batch (gradient) accumulation.

Only per-class count vectors ``(C,)`` and scalar reductions are ever
communicated; full label / prediction tensors are never gathered.
"""

from .loss import AsymmetricMultiLabelLoss
from .stats import ClassFrequencyTracker

__all__ = ["AsymmetricMultiLabelLoss", "ClassFrequencyTracker"]
__version__ = "0.1.0"
