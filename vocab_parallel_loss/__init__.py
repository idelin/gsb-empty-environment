"""Importable VocabParallel loss component."""

from .core import (
    VocabParallelCrossEntropy,
    VocabParallelCrossEntropyLoss,
    VocabParallelLoss,
    VocabParallelLossAccumulator,
    accumulate_microbatches,
    count_valid_targets,
    split_vocab_sizes,
    vocab_parallel_cross_entropy,
    vocab_parallel_loss,
)

__all__ = [
    "VocabParallelLoss",
    "VocabParallelCrossEntropy",
    "VocabParallelCrossEntropyLoss",
    "VocabParallelLossAccumulator",
    "accumulate_microbatches",
    "count_valid_targets",
    "split_vocab_sizes",
    "vocab_parallel_loss",
    "vocab_parallel_cross_entropy",
]

__version__ = "0.1.0"
