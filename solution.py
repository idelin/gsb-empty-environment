"""Convenient root-level entry point for the seqclosed package.

Typical usage::

    from solution import mine_closed_sequences

    patterns = mine_closed_sequences(
        sequences,
        min_support=1000,
        max_length=5,
        max_gap=3,
    )
"""

from seqclosed import (
    ClosedPattern,
    mine_closed_patterns,
    mine_closed_sequences,
    mine_flat_sequences,
)

__all__ = [
    "ClosedPattern",
    "mine_closed_sequences",
    "mine_closed_patterns",
    "mine_flat_sequences",
]
