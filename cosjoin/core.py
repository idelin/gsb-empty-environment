"""High-level API for exact cosine similarity joins.

The public entry point :func:`find_similar_pairs` accepts the same sparse
vector representations used by the reference pipeline and returns the edge
set as a sorted list of ``(i, j, score)`` tuples with ``i < j``.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Iterable, Sequence

import numpy as np

from . import _abi

__all__ = [
    "EdgeSet",
    "find_similar_pairs",
    "find_edge_set",
    "find_edge_arrays",
    "cosine_join",
    "join_csr",
    "coerce_csr",
]


@dataclass
class EdgeSet:
    """Compact edge set with numpy arrays and sequence-style access."""

    i: np.ndarray
    j: np.ndarray
    score: np.ndarray
    stats: dict[str, Any] = field(default_factory=dict)

    def __len__(self) -> int:
        return int(self.i.shape[0])

    def __iter__(self):
        for k in range(len(self)):
            yield int(self.i[k]), int(self.j[k]), float(self.score[k])

    def __getitem__(self, index):
        if isinstance(index, slice):
            return EdgeSet(
                self.i[index], self.j[index], self.score[index], dict(self.stats)
            )
        return int(self.i[index]), int(self.j[index]), float(self.score[index])

    def to_list(self) -> list[tuple[int, int, float]]:
        return [(int(a), int(b), float(s)) for a, b, s in zip(self.i, self.j, self.score)]

    def to_arrays(self) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
        return self.i, self.j, self.score

    def to_scipy_sparse(self, n: int | None = None):
        """Return a symmetric-ish upper-triangular CSR matrix of scores."""
        try:
            import scipy.sparse as sp
        except ImportError as exc:  # pragma: no cover
            raise ImportError("to_scipy_sparse requires scipy") from exc
        size = int(n if n is not None else (max(int(self.j.max()) + 1,
                                                 int(self.i.max()) + 1) if len(self) else 0))
        matrix = sp.coo_matrix(
            (self.score, (self.i, self.j)), shape=(size, size), dtype=np.float64
        ).tocsr()
        return matrix


def _sort_edges(ii: np.ndarray, jj: np.ndarray, ss: np.ndarray):
    if ii.size:
        order = np.lexsort((jj, ii))
        return ii[order], jj[order], ss[order]
    return ii, jj, ss


def _csr_from_coo(rows: np.ndarray, cols: np.ndarray, data: np.ndarray,
                  n: int, n_features: int) -> tuple[np.ndarray, np.ndarray, np.ndarray, int, int]:
    """Convert COO triplets to sorted CSR, summing duplicate coordinates."""
    try:
        import scipy.sparse as sp

        matrix = sp.coo_matrix(
            (np.asarray(data), (np.asarray(rows), np.asarray(cols))),
            shape=(int(n), int(n_features)),
        ).tocsr()
        matrix.sort_indices()
        return (
            np.asarray(matrix.indptr),
            np.asarray(matrix.indices),
            np.asarray(matrix.data),
            int(matrix.shape[0]),
            int(matrix.shape[1]),
        )
    except ImportError:
        rows = np.asarray(rows, dtype=np.int64)
        cols = np.asarray(cols, dtype=np.int64)
        data = np.asarray(data)
        order = np.lexsort((cols, rows))
        rows, cols, data = rows[order], cols[order], data[order]
        if rows.size == 0:
            indptr = np.zeros(int(n) + 1, dtype=np.int64)
            return indptr.astype(np.int32), np.zeros(0, dtype=np.int32), data, int(n), int(n_features)
        group_start = np.ones(rows.size, dtype=bool)
        group_start[1:] = (rows[1:] != rows[:-1]) | (cols[1:] != cols[:-1])
        starts = np.where(group_start)[0]
        summed = np.add.reduceat(data, starts)
        rows_u = rows[starts]
        cols_u = cols[starts]
        indptr = np.zeros(int(n) + 1, dtype=np.int64)
        counts = np.bincount(rows_u, minlength=int(n))
        indptr[1:] = np.cumsum(counts)
        return indptr.astype(np.int32), cols_u.astype(np.int32), np.asarray(summed), int(n), int(n_features)


def _rows_from_sequence(rows: Sequence[Any]) -> tuple[np.ndarray, np.ndarray, np.ndarray, int, int]:
    """Build COO arrays from a sequence of sparse row representations.

    Each row may be a dict ``{dim: weight}``, a sequence of ``(dim, weight)``
    pairs, or a dense sequence of weights indexed by dimension.
    """
    row_ids: list[int] = []
    col_ids: list[int] = []
    values: list[float] = []
    max_dim = -1
    for r, row in enumerate(rows):
        if isinstance(row, dict):
            items = ((int(d), float(w)) for d, w in row.items())
        elif isinstance(row, (str, bytes)):
            raise TypeError("Unsupported row representation: string")
        else:
            seq = list(row)
            if seq and isinstance(seq[0], (tuple, list)) and len(seq[0]) == 2:
                items = ((int(pair[0]), float(pair[1])) for pair in seq)
            else:
                items = ((d, float(w)) for d, w in enumerate(seq) if w != 0.0)
        for dim, weight in items:
            if weight == 0.0:
                continue
            row_ids.append(r)
            col_ids.append(dim)
            values.append(weight)
            if dim > max_dim:
                max_dim = dim
    n_features = max_dim + 1
    return (
        np.asarray(row_ids, dtype=np.int64),
        np.asarray(col_ids, dtype=np.int64),
        np.asarray(values, dtype=np.float64),
        len(rows),
        n_features,
    )


def coerce_csr(vectors: Any):
    """Normalize accepted input forms to ``(indptr, indices, data, n, n_features)``.

    Accepted forms:
      * ``scipy.sparse`` matrix (any format; converted to sorted CSR),
      * a ``(indptr, indices, data)`` CSR triple of numpy arrays,
      * a ``(rows, cols, data, (n, n_features))`` COO tuple,
      * a mapping with ``indptr/indices/data`` (and optional ``shape``),
      * a 2D numpy dense array,
      * a sequence of rows (dicts, ``(dim, weight)`` lists, or dense rows).
    """
    # scipy sparse matrices duck-type this way without importing scipy here.
    if hasattr(vectors, "tocsr") and hasattr(vectors, "indptr") and hasattr(vectors, "indices"):
        matrix = vectors.tocsr()
        try:
            matrix.sort_indices()
        except Exception:
            pass
        return (
            np.asarray(matrix.indptr),
            np.asarray(matrix.indices),
            np.asarray(matrix.data),
            int(matrix.shape[0]),
            int(matrix.shape[1]),
        )

    # A sequence (or 1-D object array) of per-row sparse matrices.
    if isinstance(vectors, (list, tuple)) or (
        isinstance(vectors, np.ndarray) and vectors.ndim == 1
    ):
        seq = list(vectors)
        if seq and all(
            hasattr(row, "tocsr") and hasattr(row, "shape") and hasattr(row, "indices")
            for row in seq
        ):
            try:
                import scipy.sparse as sp

                matrix = sp.vstack([row.tocsr() for row in seq]).tocsr()
                matrix.sort_indices()
                return (
                    np.asarray(matrix.indptr),
                    np.asarray(matrix.indices),
                    np.asarray(matrix.data),
                    int(matrix.shape[0]),
                    int(matrix.shape[1]),
                )
            except ImportError as exc:  # pragma: no cover
                raise TypeError("Stacking sparse row matrices requires scipy") from exc

    if isinstance(vectors, dict) and "indices" in vectors and "data" in vectors:
        indptr = np.asarray(vectors["indptr"])
        indices = np.asarray(vectors["indices"])
        data = np.asarray(vectors["data"])
        shape = vectors.get("shape")
        if shape is not None:
            n, n_features = int(shape[0]), int(shape[1])
        else:
            n = int(indptr.size - 1)
            n_features = int(indices.max()) + 1 if indices.size else 0
        return indptr, indices, data, n, n_features

    if isinstance(vectors, np.ndarray):
        if vectors.ndim == 1:
            row_ids, col_ids, data, n, n_features = _rows_from_sequence(list(vectors))
            return _csr_from_coo(row_ids, col_ids, data, n, n_features)
        if vectors.ndim != 2:
            raise ValueError("numpy input must be a 2D matrix")
        rows, cols = np.nonzero(vectors)
        data = np.asarray(vectors[rows, cols])
        return _csr_from_coo(rows, cols, data, vectors.shape[0], vectors.shape[1])

    if isinstance(vectors, (tuple, list)):
        if len(vectors) == 3 and all(hasattr(v, "shape") or isinstance(v, Sequence) for v in vectors):
            first, second, third = vectors
            first_arr = np.asarray(first)
            second_arr = np.asarray(second)
            third_arr = np.asarray(third)
            # CSR triple: indptr is monotonic with last == len(indices).
            if first_arr.ndim == 1 and first_arr.size >= 1 and (
                first_arr[-1] == second_arr.size
            ):
                n = int(first_arr.size - 1)
                n_features = int(second_arr.max()) + 1 if second_arr.size else 0
                return first_arr, second_arr, third_arr, n, n_features
        if len(vectors) == 4:
            rows, cols, data, shape = vectors
            shape_arr = np.asarray(shape)
            is_shape = (
                shape_arr.ndim == 1
                and shape_arr.size == 2
                and shape_arr.dtype.kind in ("i", "u")
            )
            if is_shape:
                return _csr_from_coo(
                    np.asarray(rows), np.asarray(cols), np.asarray(data),
                    int(shape_arr[0]), int(shape_arr[1]),
                )
        # Sequence of sparse rows.
        rows, cols, data, n, n_features = _rows_from_sequence(vectors)
        return _csr_from_coo(rows, cols, data, n, n_features)

    raise TypeError(
        "Unsupported input type %r; pass a scipy sparse matrix, a CSR "
        "(indptr, indices, data) triple, a COO (rows, cols, data, shape) "
        "tuple, or a sequence of sparse rows." % type(vectors)
    )


def join_csr(vectors: Any, threshold: float = 0.85) -> EdgeSet:
    """Run the native exact join and return a sorted :class:`EdgeSet`."""
    threshold = float(threshold)
    if not (0.0 < threshold <= 1.0):
        raise ValueError(f"threshold must be in (0, 1], got {threshold!r}")

    indptr, indices, data, n, n_features = coerce_csr(vectors)
    if n == 0:
        return EdgeSet(
            np.empty(0, dtype=np.int64),
            np.empty(0, dtype=np.int64),
            np.empty(0, dtype=np.float64),
            {"count": 0},
        )

    result = _abi.run_csr(indptr, indices, data, n, n_features, threshold)
    try:
        ii, jj, ss = _abi.extract_edges(result)
        ii, jj, ss = _sort_edges(ii, jj, ss)
        stats = {
            "count": int(result.count),
            "candidates": int(result.candidates),
            "touches": int(result.touches),
            "prefix_keys": int(result.prefix_keys),
            "bound_rejected": int(result.bound_rejected),
            "bound_survived": int(result.bound_survived),
            "build_seconds": float(result.build_seconds),
            "join_seconds": float(result.join_seconds),
            "total_seconds": float(result.total_seconds),
            "engine_version": _abi.library_version(),
        }
    finally:
        _abi.free_result(result)
    return EdgeSet(ii, jj, ss, stats)


def find_edge_set(vectors: Any, threshold: float = 0.85) -> EdgeSet:
    """Return the edge set as an :class:`EdgeSet` of sorted arrays."""
    return join_csr(vectors, threshold)


def find_edge_arrays(
    vectors: Any, threshold: float = 0.85
) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Return ``(i, j, scores)`` numpy arrays sorted by ``(i, j)``."""
    edge_set = join_csr(vectors, threshold)
    return edge_set.i, edge_set.j, edge_set.score


def find_similar_pairs(
    vectors: Any,
    threshold: float = 0.85,
    *,
    return_arrays: bool = False,
) -> list[tuple[int, int, float]] | tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Find all vector pairs with cosine similarity ``>= threshold``.

    Parameters
    ----------
    vectors:
        Sparse vectors in any supported form (see :func:`coerce_csr`).
        Vectors are expected to be L2-normalized as in the reference
        pipeline; the engine nevertheless computes true cosine scores from
        the supplied weights, so pre-normalization is not required.
    threshold:
        Cosine cutoff in ``(0, 1]`` (default ``0.85``).
    return_arrays:
        If true, return ``(i, j, score)`` numpy arrays instead of a list
        of ``(i, j, score)`` tuples.

    Returns
    -------
    list[tuple[int, int, float]]
        Edges with ``i < j``, sorted by ``(i, j)``; scores are float64
        cosine similarities computed in the native engine.
    """
    edge_set = join_csr(vectors, threshold)
    if return_arrays:
        return edge_set.i, edge_set.j, edge_set.score
    return edge_set.to_list()


# Descriptive alias matching common naming in similarity-join codebases.
cosine_join = find_similar_pairs


class CosineJoin:
    """Stateful-ish wrapper with a scikit-learn-like ``fit_predict`` API.

    The engine itself is stateless across calls; this class only binds the
    threshold and remembers the last :class:`EdgeSet` for convenience.
    """

    def __init__(self, threshold: float = 0.85):
        self.threshold = float(threshold)
        self.last_edges: EdgeSet | None = None

    def fit_predict(self, vectors: Any, threshold: float | None = None) -> list[tuple[int, int, float]]:
        cutoff = self.threshold if threshold is None else float(threshold)
        self.last_edges = join_csr(vectors, cutoff)
        return self.last_edges.to_list()

    def predict(self, vectors: Any, threshold: float | None = None) -> EdgeSet:
        cutoff = self.threshold if threshold is None else float(threshold)
        self.last_edges = join_csr(vectors, cutoff)
        return self.last_edges

    def join(self, vectors: Any, threshold: float | None = None) -> EdgeSet:
        return self.predict(vectors, threshold)


# Additional discoverable aliases for harnesses with different naming.
run = find_similar_pairs
detect_similar_pairs = find_similar_pairs
find_near_duplicates = find_similar_pairs
near_duplicate_pairs = find_similar_pairs
