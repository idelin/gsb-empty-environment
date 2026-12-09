from __future__ import annotations

from ._core import (
    MatchResult,
    SparseBipartiteMatcher,
    from_csr,
    from_edges,
    from_matrix,
    match,
    solve,
    solve_csr,
    solve_sparse,
)
from .errors import (
    InfeasibleEdgeError,
    InvalidCostError,
    NoPerfectMatchingError,
    SparseMatchingError,
)
from .reference import (
    ReferenceSparseBipartiteMatcher,
    pure_python_solve,
    python_solve,
    reference_solve,
    reference_solve_csr,
)

Matcher = SparseBipartiteMatcher
PyMatcher = ReferenceSparseBipartiteMatcher
ReferenceMatcher = ReferenceSparseBipartiteMatcher

__all__ = [
    "MatchResult",
    "SparseBipartiteMatcher",
    "Matcher",
    "ReferenceSparseBipartiteMatcher",
    "ReferenceMatcher",
    "PyMatcher",
    "solve",
    "match",
    "solve_csr",
    "solve_sparse",
    "from_matrix",
    "from_edges",
    "from_csr",
    "reference_solve",
    "reference_solve_csr",
    "pure_python_solve",
    "python_solve",
    "NoPerfectMatchingError",
    "InfeasibleEdgeError",
    "InvalidCostError",
    "SparseMatchingError",
]
