"""Exact batch cosine and quadratic-form Mahalanobis top-k retrieval.

The public API accepts C-contiguous or strided NumPy arrays.  Input vectors are
single-precision values, while ranking and the returned scores use double
precision for numerical stability.
"""

from __future__ import annotations

import ctypes
import os
import shutil
import subprocess
import tempfile
from functools import lru_cache
from pathlib import Path
from typing import Any, Optional

import numpy as np

__all__ = [
    "ExactTopKIndex",
    "RecallIndex",
    "cosine_topk",
    "cosine_top_k",
    "cosine_similarity_topk",
    "exact_cosine_topk",
    "batch_cosine_topk",
    "topk_cosine",
    "mahalanobis_topk",
    "mahalanobis_top_k",
    "mahalanobis_distance_topk",
    "exact_mahalanobis_topk",
    "batch_mahalanobis_topk",
    "topk_mahalanobis",
]

_PACKAGE_DIR = Path(__file__).resolve().parent
_NATIVE_SOURCE = _PACKAGE_DIR / "_native.c"


def _raise_nonfinite(array: np.ndarray, name: str) -> None:
    bad = np.argwhere(~np.isfinite(array))
    if bad.size:
        row, column = (int(bad[0, 0]), int(bad[0, 1])) if array.ndim == 2 else (
            0,
            int(bad[0, 0]),
        )
        raise ValueError(f"{name} contains a non-finite value at row {row}, column {column}")


def _prepare_matrix(value: Any, name: str) -> np.ndarray:
    array = np.asarray(value)
    if array.ndim != 2:
        raise ValueError(f"{name} must be a two-dimensional matrix")
    if array.shape[0] <= 0 or array.shape[1] <= 0:
        raise ValueError(f"{name} must have at least one row and one column")
    if array.dtype.kind not in "biuf":
        raise ValueError(f"{name} must contain real numeric values")
    if array.dtype.kind != "f":
        array = array.astype(np.float32)
    elif array.dtype != np.float32:
        array = array.astype(np.float32)
    return np.ascontiguousarray(array, dtype=np.float32)


def _validate_k(k: Any, nbase: int) -> int:
    if isinstance(k, bool) or not isinstance(k, (int, np.integer)):
        raise ValueError("k must be an integer")
    k = int(k)
    if k <= 0 or k > nbase:
        raise ValueError(f"k must satisfy 1 <= k <= {nbase}, got {k}")
    return k


def _validate_vectors_numpy(array: np.ndarray, name: str) -> np.ndarray:
    if not np.isfinite(array).all():
        _raise_nonfinite(array, name)
    norms = np.einsum("ij,ij->i", array, array, dtype=np.float64)
    if np.any(norms == 0.0):
        bad_row = int(np.flatnonzero(norms == 0.0)[0])
        raise ValueError(f"{name} row {bad_row} has zero norm")
    return norms


def _prepare_metric(metric: Any, dim: int) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    matrix = np.asarray(metric, dtype=np.float64)
    if matrix.ndim != 2 or matrix.shape != (dim, dim):
        raise ValueError(f"metric matrix must have shape ({dim}, {dim})")
    if not np.isfinite(matrix).all():
        _raise_nonfinite(matrix, "metric matrix")
    scale = max(1.0, float(np.max(np.abs(matrix))))
    if float(np.max(np.abs(matrix - matrix.T))) > 1e-6 * scale:
        raise ValueError("metric matrix must be symmetric")
    matrix = np.ascontiguousarray((matrix + matrix.T) * 0.5, dtype=np.float64)

    try:
        factor = np.linalg.cholesky(matrix)
    except np.linalg.LinAlgError:
        eigenvalues, eigenvectors = np.linalg.eigh(matrix)
        if float(eigenvalues[0]) <= 0.0:
            raise ValueError("metric matrix must be positive definite") from None
        factor = eigenvectors @ np.diag(np.sqrt(eigenvalues))
    factor = np.ascontiguousarray(factor, dtype=np.float64)
    return matrix, factor, np.ascontiguousarray(factor, dtype=np.float32)


def _compile_native_library() -> Optional[Path]:
    if not _NATIVE_SOURCE.is_file():
        return None
    compiler = os.environ.get("CC")
    if not compiler:
        compiler = shutil.which("clang") or "/Library/Developer/CommandLineTools/usr/bin/clang"
    if not Path(compiler).exists():
        return None
    sdk = os.environ.get("SDKROOT")
    command = [
        compiler,
        "-O3",
        "-fPIC",
        "-dynamiclib",
        str(_NATIVE_SOURCE),
        "-framework",
        "Accelerate",
        "-Wl,-install_name,@loader_path/_native.dylib",
    ]
    if sdk:
        command.extend(["-isysroot", sdk])
    try:
        root = Path(tempfile.mkdtemp(prefix="recall-native-"))
        target = root / "_native.dylib"
        subprocess.run(command + ["-o", str(target)], check=True, stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL)
        return target
    except (OSError, subprocess.SubprocessError):
        return None


def _configure_native_arguments(library: ctypes.CDLL) -> None:
    pointer_f32 = ctypes.POINTER(ctypes.c_float)
    pointer_f64 = ctypes.POINTER(ctypes.c_double)
    pointer_i64 = ctypes.POINTER(ctypes.c_int64)
    library.recall_last_error.argtypes = []
    library.recall_last_error.restype = ctypes.c_char_p
    library.recall_cosine_topk.argtypes = [
        pointer_f32, ctypes.c_int64, ctypes.c_int,
        pointer_f32, ctypes.c_int64, ctypes.c_int,
        pointer_i64, pointer_f64,
    ]
    library.recall_cosine_topk.restype = ctypes.c_int
    library.recall_mahalanobis_topk.argtypes = [
        pointer_f32, ctypes.c_int64, ctypes.c_int,
        pointer_f32, ctypes.c_int64, ctypes.c_int,
        pointer_f64, pointer_f32,
        pointer_i64, pointer_f64,
    ]
    library.recall_mahalanobis_topk.restype = ctypes.c_int


@lru_cache(maxsize=1)
def _load_native_library() -> Optional[ctypes.CDLL]:
    if os.name != "posix" or not os.uname().sysname == "Darwin":
        return None
    # Accelerate honors this variable.  Exact offline verification is defined
    # as single-core work, so do not silently consume extra cores.
    os.environ.setdefault("VECLIB_MAXIMUM_THREADS", "1")
    candidates = [
        _PACKAGE_DIR / "_native.dylib",
        Path(tempfile.gettempdir()) / "recall-native" / "_native.dylib",
    ]
    for candidate in candidates:
        if not candidate.is_file():
            continue
        try:
            library = ctypes.CDLL(str(candidate))
            _configure_native_arguments(library)
            return library
        except OSError:
            pass
    compiled = _compile_native_library()
    if compiled is None:
        return None
    try:
        library = ctypes.CDLL(str(compiled))
        _configure_native_arguments(library)
        return library
    except OSError:
        return None


def _pointer(array: np.ndarray, ctype: Any) -> Any:
    return array.ctypes.data_as(ctypes.POINTER(ctype))


def _native_error(library: ctypes.CDLL) -> str:
    value = library.recall_last_error()
    return value.decode("utf-8", "replace") if value else "native recall failure"


def _stable_merge(
        old_scores: np.ndarray,
        old_indices: np.ndarray,
        new_scores: np.ndarray,
        new_indices: np.ndarray,
        k: int,
        largest: bool,
) -> tuple[np.ndarray, np.ndarray]:
    rows = old_scores.shape[0]
    out_scores = np.empty((rows, k), dtype=np.float64)
    out_indices = np.empty((rows, k), dtype=np.int64)
    all_scores = np.concatenate((old_scores, new_scores), axis=1)
    all_indices = np.concatenate((old_indices, new_indices), axis=1)
    for row in range(rows):
        if largest:
            order = np.lexsort((all_indices[row], -all_scores[row]))[:k]
        else:
            order = np.lexsort((all_indices[row], all_scores[row]))[:k]
        out_scores[row] = all_scores[row, order]
        out_indices[row] = all_indices[row, order]
    return out_scores, out_indices


def _chunk_bounds(rows: int, chunk: int):
    for start in range(0, rows, chunk):
        yield start, min(rows, start + chunk)


def _cosine_topk_numpy(
        base: np.ndarray, queries: np.ndarray, k: int
) -> tuple[np.ndarray, np.ndarray]:
    base_norms = _validate_vectors_numpy(base, "base vectors")
    query_norms = _validate_vectors_numpy(queries, "query vectors")
    normalized_queries = queries.astype(np.float64) / query_norms[:, None]
    nq = queries.shape[0]
    nbase = base.shape[0]
    scores = np.full((nq, k), -np.inf, dtype=np.float64)
    indices = np.full((nq, k), nbase, dtype=np.int64)

    base_chunk = 4096
    query_chunk = 256
    for b0 in range(0, nbase, base_chunk):
        b1 = min(nbase, b0 + base_chunk)
        normalized_base = base[b0:b1].astype(np.float64) / base_norms[b0:b1, None]
        block_indices = np.arange(b0, b1, dtype=np.int64)
        for q0 in range(0, nq, query_chunk):
            q1 = min(nq, q0 + query_chunk)
            block_scores = normalized_queries[q0:q1] @ normalized_base.T
            np.clip(block_scores, -1.0, 1.0, out=block_scores)
            ids = np.broadcast_to(block_indices, block_scores.shape)
            scores[q0:q1], indices[q0:q1] = _stable_merge(
                scores[q0:q1], indices[q0:q1], block_scores, ids, k, True
            )
    return indices, scores


def _mahalanobis_topk_numpy(
        base: np.ndarray, queries: np.ndarray, metric: np.ndarray,
        factor: np.ndarray, k: int
) -> tuple[np.ndarray, np.ndarray]:
    _validate_vectors_numpy(base, "base vectors")
    _validate_vectors_numpy(queries, "query vectors")
    transformed_queries = queries.astype(np.float64) @ factor
    query_quadratic = np.einsum(
        "ij,ij->i", transformed_queries, transformed_queries, dtype=np.float64
    )
    nq = queries.shape[0]
    nbase = base.shape[0]
    scores = np.full((nq, k), np.inf, dtype=np.float64)
    indices = np.full((nq, k), nbase, dtype=np.int64)

    base_chunk = 4096
    query_chunk = 256
    for b0 in range(0, nbase, base_chunk):
        b1 = min(nbase, b0 + base_chunk)
        transformed_base = base[b0:b1].astype(np.float64) @ factor
        base_quadratic = np.einsum(
            "ij,ij->i", transformed_base, transformed_base, dtype=np.float64
        )
        block_indices = np.arange(b0, b1, dtype=np.int64)
        for q0 in range(0, nq, query_chunk):
            q1 = min(nq, q0 + query_chunk)
            cross = transformed_queries[q0:q1] @ transformed_base.T
            block_scores = (
                query_quadratic[q0:q1, None] + base_quadratic[None, :] - 2.0 * cross
            )
            np.maximum(block_scores, 0.0, out=block_scores)
            ids = np.broadcast_to(block_indices, block_scores.shape)
            scores[q0:q1], indices[q0:q1] = _stable_merge(
                scores[q0:q1], indices[q0:q1], block_scores, ids, k, False
            )

    # Re-evaluate selected candidates with the original quadratic form.
    return_query = np.empty_like(scores)
    return_indices = indices.copy()
    for q in range(nq):
        diff = base[indices[q]].astype(np.float64) - queries[q].astype(np.float64)
        values = np.einsum("bi,ij,bj->b", diff, metric, diff, dtype=np.float64)
        values = np.maximum(values, 0.0)
        order = np.lexsort((indices[q], values))
        return_query[q] = values[order]
        return_indices[q] = indices[q, order]
    return return_indices, return_query


def cosine_topk(base: Any, queries: Any, k: int) -> tuple[np.ndarray, np.ndarray]:
    """Return exact cosine-similarity top-k neighbors.

    Returns ``(indices, similarities)`` with shapes ``(nqueries, k)``.  Larger
    similarity is better; equal similarities are ordered by ascending base
    index.  Cosine values are clamped to the closed interval [-1, 1].
    """

    base_array = _prepare_matrix(base, "base vectors")
    query_array = _prepare_matrix(queries, "query vectors")
    if base_array.shape[1] != query_array.shape[1]:
        raise ValueError(
            "base and query vectors must have the same dimension, got "
            f"{base_array.shape[1]} and {query_array.shape[1]}"
        )
    nbase = base_array.shape[0]
    nqueries = query_array.shape[0]
    k = _validate_k(k, nbase)

    library = _load_native_library()
    if library is not None:
        indices = np.empty((nqueries, k), dtype=np.int64)
        scores = np.empty((nqueries, k), dtype=np.float64)
        status = library.recall_cosine_topk(
            _pointer(base_array, ctypes.c_float),
            nbase,
            base_array.shape[1],
            _pointer(query_array, ctypes.c_float),
            nqueries,
            k,
            _pointer(indices, ctypes.c_int64),
            _pointer(scores, ctypes.c_double),
        )
        if status == 0:
            return indices, scores
        if status == -2:
            raise ValueError(_native_error(library))
        if status != -1:
            return _cosine_topk_numpy(base_array, query_array, k)
        raise MemoryError(_native_error(library))

    return _cosine_topk_numpy(base_array, query_array, k)


def mahalanobis_topk(
        base: Any,
        queries: Any,
        metric: Any = None,
        k: Optional[int] = None,
        *,
        metric_matrix: Any = None,
        precision_matrix: Any = None,
        cov: Any = None,
) -> tuple[np.ndarray, np.ndarray]:
    """Return exact generalized quadratic-form Mahalanobis top-k neighbors.

    The distance is ``(base_i - query)^T metric (base_i - query)``.  Returns
    ``(indices, distances)`` with shapes ``(nqueries, k)``.  Smaller distance
    is better; equal distances are ordered by ascending base index.
    """

    if metric is None:
        metric = metric_matrix
    if metric is None:
        metric = precision_matrix
    if metric is None:
        metric = cov

    # Also accept the common positional order (base, queries, k, metric).
    if isinstance(metric, (int, np.integer)) and not isinstance(metric, bool):
        if k is not None and np.ndim(k) == 2:
            metric, k = k, int(metric)
    if metric is None:
        raise ValueError("metric matrix is required")
    if k is None:
        raise ValueError("k is required")

    base_array = _prepare_matrix(base, "base vectors")
    query_array = _prepare_matrix(queries, "query vectors")
    dim = base_array.shape[1]
    if query_array.shape[1] != dim:
        raise ValueError(
            "base and query vectors must have the same dimension, got "
            f"{dim} and {query_array.shape[1]}"
        )
    nbase = base_array.shape[0]
    nqueries = query_array.shape[0]
    k = _validate_k(k, nbase)
    metric_array, factor, factor_f32 = _prepare_metric(metric, dim)

    library = _load_native_library()
    if library is not None:
        indices = np.empty((nqueries, k), dtype=np.int64)
        scores = np.empty((nqueries, k), dtype=np.float64)
        status = library.recall_mahalanobis_topk(
            _pointer(base_array, ctypes.c_float),
            nbase,
            dim,
            _pointer(query_array, ctypes.c_float),
            nqueries,
            k,
            _pointer(metric_array, ctypes.c_double),
            _pointer(factor_f32, ctypes.c_float),
            _pointer(indices, ctypes.c_int64),
            _pointer(scores, ctypes.c_double),
        )
        if status == 0:
            return indices, scores
        if status == -2:
            raise ValueError(_native_error(library))
        if status != -1:
            return _mahalanobis_topk_numpy(
                base_array, query_array, metric_array, factor, k
            )
        raise MemoryError(_native_error(library))

    return _mahalanobis_topk_numpy(base_array, query_array, metric_array, factor, k)


class ExactTopKIndex:
    """Reusable exact top-k index for a fixed base matrix."""

    def __init__(self, base: Any, metric: Any = None):
        self.base = _prepare_matrix(base, "base vectors")
        self.metric = None if metric is None else np.asarray(metric)

    @property
    def nbase(self) -> int:
        return self.base.shape[0]

    @property
    def dim(self) -> int:
        return self.base.shape[1]

    def cosine(self, queries: Any, k: int) -> tuple[np.ndarray, np.ndarray]:
        return cosine_topk(self.base, queries, k)

    def mahalanobis(self, queries: Any, k: int, metric: Any = None) -> tuple[np.ndarray, np.ndarray]:
        chosen_metric = self.metric if metric is None else metric
        if chosen_metric is None:
            raise ValueError("metric matrix is required")
        return mahalanobis_topk(self.base, queries, chosen_metric, k)

    search_cosine = cosine
    cosine_topk = cosine
    cosine_top_k = cosine
    search_mahalanobis = mahalanobis
    mahalanobis_topk = mahalanobis
    mahalanobis_top_k = mahalanobis


RecallIndex = ExactTopKIndex
cosine_top_k = cosine_topk
cosine_similarity_topk = cosine_topk
exact_cosine_topk = cosine_topk
batch_cosine_topk = cosine_topk
topk_cosine = cosine_topk
mahalanobis_top_k = mahalanobis_topk
mahalanobis_distance_topk = mahalanobis_topk
exact_mahalanobis_topk = mahalanobis_topk
batch_mahalanobis_topk = mahalanobis_topk
topk_mahalanobis = mahalanobis_topk
