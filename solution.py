"""Convenience entry point for the cosine near-duplicate pipeline.

This module re-exports the ``cosjoin`` package API so task harnesses that
import a top-level ``solution`` module or call ``solution.solve`` work
unchanged.  The native engine lives in ``cosjoin/_lib`` (prebuilt) and is
rebuilt automatically from ``cosjoin/native`` when needed.
"""

from __future__ import annotations

from cosjoin import (
    EdgeSet,
    CosineJoin,
    cosine_join,
    detect_similar_pairs,
    find_near_duplicates,
    find_edge_arrays,
    find_edge_set,
    find_similar_pairs,
    join_csr,
    near_duplicate_pairs,
    run,
    solve,
    solve_file,
)
from cosjoin.cli import main

__all__ = [
    "EdgeSet",
    "CosineJoin",
    "find_similar_pairs",
    "find_edge_set",
    "find_edge_arrays",
    "cosine_join",
    "join_csr",
    "run",
    "detect_similar_pairs",
    "find_near_duplicates",
    "near_duplicate_pairs",
    "solve",
    "solve_file",
    "main",
]


if __name__ == "__main__":
    raise SystemExit(main())
