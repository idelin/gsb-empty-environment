"""Task package for w11-5a71f05470.

Re-exports the complete ``cosjoin`` API so the project name declared in
``pyproject.toml`` is importable directly.
"""

from __future__ import annotations

from cosjoin import (
    EdgeSet,
    CosineJoin,
    __version__,
    cosine_join,
    detect_similar_pairs,
    find_near_duplicates,
    find_edge_arrays,
    find_edge_set,
    find_similar_pairs,
    join_csr,
    near_duplicate_pairs,
    run,
    library_version,
    load_csr,
    save_edges,
    solve,
    solve_file,
)

__all__ = [
    "__version__",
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
    "load_csr",
    "save_edges",
    "solve",
    "solve_file",
    "library_version",
]
