"""High-performance exact closed frequent subsequence mining.

The public entry point is :func:`mine_closed_sequences`.  The native C++
core is loaded through ``ctypes``; a compact pure-Python implementation is
used only if the platform library cannot be loaded or built.
"""

from .api import (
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

__version__ = "1.0.0"
