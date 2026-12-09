"""Alias module for callers expecting ``closed_pattern_miner``."""

from solution import (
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
