"""High-level Python API for the native conformal polyline decimator."""

from __future__ import annotations

import math
from array import array
from typing import Any, Sequence

try:  # NumPy is the analysis host's standard array runtime, but is optional.
    import numpy as np
except ImportError:  # pragma: no cover - exercised only without NumPy
    np = None  # type: ignore[assignment]

try:  # The compiled extension is used by packaged builds and in-place builds.
    from . import _native as _native
except Exception:  # pragma: no cover - fallback when the extension is absent
    _native = None  # type: ignore[assignment]


__all__ = [
    "decimate_indices",
    "reference_decimate_indices",
    "native_available",
]


def native_available() -> bool:
    """Return whether the compiled C core can be imported."""
    return _native is not None


def _validate_tolerance(tolerance: Any) -> float:
    try:
        value = float(tolerance)
    except (TypeError, ValueError, OverflowError) as exc:
        raise TypeError("tolerance must be a non-negative real number") from exc
    if math.isnan(value) or value < 0.0:
        raise ValueError("tolerance must be non-negative")
    return value


def _is_nan(value: Any) -> bool:
    try:
        return bool(math.isnan(value))
    except TypeError:
        return False


def _empty_index_result() -> Any:
    if np is not None:
        return np.empty(0, dtype=np.int64)
    return []


def _index_result_from_list(indices: Sequence[int]) -> Any:
    if np is not None:
        return np.asarray(indices, dtype=np.int64)
    return list(indices)


def _pack_native_indices(raw: bytearray) -> Any:
    if np is not None:
        # np.frombuffer over a mutable bytearray returns a writable view and
        # keeps the packed index buffer alive through its base object.
        return np.frombuffer(raw, dtype=np.int64)
    result = array("q")
    result.frombytes(raw)
    return result


def _python_find_split(
    timestamps: Sequence[float],
    values: Sequence[float],
    lo: int,
    hi: int,
    tolerance: float,
) -> int | None:
    t0 = timestamps[lo]
    t1 = timestamps[hi]
    y0 = values[lo]
    y1 = values[hi]
    dt = t1 - t0
    dy = y1 - y0
    denominator = math.hypot(dt, dy)

    best: int | None = None
    best_metric = -1.0

    if denominator == 0.0:
        for index in range(lo + 1, hi):
            metric = math.hypot(timestamps[index] - t0, values[index] - y0)
            if metric > best_metric:
                best_metric = metric
                best = index
        if best is not None and best_metric > tolerance:
            return best
        return None

    for index in range(lo + 1, hi):
        ti = timestamps[index]
        yi = values[index]
        cross = dy * ti - dt * yi + t1 * y0 - y1 * t0
        metric = abs(cross)
        if metric > best_metric:
            best_metric = metric
            best = index

    if best is None:
        return None
    if best_metric / denominator > tolerance:
        return best
    return None


def reference_decimate_indices(
    timestamps: Sequence[float],
    values: Sequence[float],
    tolerance: float = 0.0,
) -> Any:
    """Pure-Python implementation of the documented contract.

    This function is both the readable fallback and an independent oracle for
    the compiled core.  It accepts ordinary Python sequences and NumPy arrays.
    """
    tolerance = _validate_tolerance(tolerance)
    n = len(timestamps)
    if len(values) != n:
        raise ValueError("timestamps and values must have the same length")
    if n == 0:
        return _empty_index_result()

    keep = bytearray(n)
    position = 0

    while position < n:
        if _is_nan(timestamps[position]) or _is_nan(values[position]):
            keep[position] = 1
            position += 1
            continue

        run_lo = position
        while position < n:
            if (_is_nan(timestamps[position]) or
                    _is_nan(values[position])):
                break
            position += 1
        run_hi = position - 1

        keep[run_lo] = 1
        keep[run_hi] = 1

        stack: list[tuple[int, int]] = [(run_lo, run_hi)]
        while stack:
            lo, hi = stack.pop()
            if hi - lo < 2:
                continue

            pivot = _python_find_split(
                timestamps, values, lo, hi, tolerance)
            if pivot is None:
                continue

            keep[pivot] = 1
            stack.append((lo, pivot))
            stack.append((pivot, hi))

    indices = [index for index, marked in enumerate(keep) if marked]
    return _index_result_from_list(indices)


def decimate_indices(
    timestamps: Any,
    values: Any,
    tolerance: Any = None,
    *,
    tol: Any = None,
    epsilon: Any = None,
    eps: Any = None,
    backend: str = "auto",
) -> Any:
    """Return sorted original indices selected by perpendicular RDP thinning.

    Parameters
    ----------
    timestamps:
        Monotone non-decreasing one-dimensional timestamps.  Any buffer-protocol
        numeric array is accepted, including non-contiguous NumPy strided views.
    values:
        One-dimensional floating observations with the same length.
    tolerance:
        Non-negative maximum perpendicular distance retained by a segment.
    backend:
        ``"auto"`` uses the C core when available, ``"native"`` forces it,
        and ``"python"`` uses the pure-Python reference implementation.

    Returns
    -------
    numpy.ndarray
        Sorted ``int64`` original indices when NumPy is available; otherwise a
        compact :class:`array.array` of signed 64-bit indices.
    """
    if backend not in ("auto", "native", "python"):
        raise ValueError("backend must be 'auto', 'native', or 'python'")
    if tolerance is None:
        tolerance = tol if tol is not None else (
            epsilon if epsilon is not None else (
                eps if eps is not None else 0.0))
    tolerance = _validate_tolerance(tolerance)

    if backend == "python":
        return reference_decimate_indices(timestamps, values, tolerance)

    if _native is not None:
        try:
            raw_indices = _native.decimate_raw(
                timestamps, values, tolerance)
        except (TypeError, ValueError):
            if backend == "native":
                raise
        else:
            return _pack_native_indices(raw_indices)

    if backend == "native":
        raise RuntimeError(
            "native waveform_decimator extension is not available; "
            "build it with `python setup.py build_ext --inplace`")

    return reference_decimate_indices(timestamps, values, tolerance)


# Descriptive aliases used by common analysis-host call sites.
rdp_indices = decimate_indices
perpendicular_decimate = decimate_indices
thin_indices = decimate_indices
decimate = decimate_indices
downsample_indices = decimate_indices
