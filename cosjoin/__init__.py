"""cosjoin: exact, native-accelerated cosine similarity join for sparse vectors.

Typical usage::

    import scipy.sparse as sp
    from cosjoin import find_similar_pairs

    X = sp.load_npz("vectors.npz").tocsr()
    edges = find_similar_pairs(X, threshold=0.85)
    # edges: [(i, j, cosine_score), ...], sorted by (i, j), i < j

The hot path is a single-threaded C++17 engine shipped as a shared library
and loaded through ctypes; no compilation is required at import time because
a prebuilt library is bundled for the target platform.
"""

from __future__ import annotations

from ._abi import library_version
from .core import (
    EdgeSet,
    CosineJoin,
    coerce_csr,
    cosine_join,
    detect_similar_pairs,
    find_near_duplicates,
    find_edge_arrays,
    find_edge_set,
    find_similar_pairs,
    join_csr,
    near_duplicate_pairs,
    run,
)
from .io import load_csr, save_edges, solve_file

__version__ = "1.0.0"
__all__ = [
    "__version__",
    "EdgeSet",
    "CosineJoin",
    "find_similar_pairs",
    "find_edge_set",
    "find_edge_arrays",
    "cosine_join",
    "join_csr",
    "coerce_csr",
    "run",
    "detect_similar_pairs",
    "find_near_duplicates",
    "near_duplicate_pairs",
    "load_csr",
    "save_edges",
    "solve_file",
    "library_version",
]


def solve(input_path: str, output_path: str, threshold: float = 0.85):
    """File-to-file entry point (see :func:`cosjoin.io.solve_file`)."""
    return solve_file(input_path, output_path, threshold)
