"""Short alias module for the seqclosed public API."""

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
