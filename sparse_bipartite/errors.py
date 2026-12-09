from __future__ import annotations


class SparseMatchingError(Exception):
    pass


class NoPerfectMatchingError(SparseMatchingError):
    pass


class InfeasibleEdgeError(SparseMatchingError):
    pass


class InvalidCostError(SparseMatchingError, ValueError):
    pass
