"""NumPy-accelerated reference baseline for the DTW benchmark.

This is a conventional NumPy implementation used as the performance
baseline: the multichannel frame distance for an entire band row is
vectorized with broadcasting, while the causal DTW scan along the window
is expressed with Python-list recurrence steps (the horizontal dependency
is inherently sequential).  It implements the same band, cutoff and
non-finite rules as :mod:`mc_dtw.reference`; costs agree with the C kernel
to floating-point tolerance on finite inputs (tie choices only affect
paths, which this baseline does not reconstruct).

NumPy is an optional benchmark dependency; the core package and the C
extension have no NumPy dependency.
"""
from __future__ import annotations

import math
import operator
from typing import Any

__all__ = ["dtw_pair_numpy", "pairwise_numpy_reference"]


def _as_float64_2d(a: Any, name: str) -> tuple["Any", int, int]:
    import numpy as np

    array = np.asarray(a, dtype=np.float64)
    if array.ndim != 2:
        raise ValueError(f"{name} must be 2-D (length, channels)")
    length, channels = array.shape
    if length == 0 or channels == 0:
        raise ValueError(f"{name} must be non-empty")
    return array, int(length), int(channels)


def dtw_pair_numpy(
    a: Any,
    b: Any,
    window: int | None = None,
    cutoff: float | None = None,
) -> tuple[float, bool]:
    """Return ``(cost, truncated)`` for one banded DTW pair (NumPy baseline)."""
    import numpy as np

    a_arr, na, ca = _as_float64_2d(a, "a")
    b_arr, nb, cb = _as_float64_2d(b, "b")
    if ca != cb:
        raise ValueError(f"channel count mismatch: {ca} vs {cb}")
    channels = ca

    if window is None:
        w = max(na, nb) - 1
    else:
        if isinstance(window, bool):
            raise TypeError("window must be an integer, not bool")
        w = operator.index(window)
        if w < 0:
            raise ValueError("window must be non-negative")
    if w < abs(na - nb):
        raise ValueError(
            f"window={w} is smaller than the endpoint length gap "
            f"{abs(na - nb)}"
        )
    cut = math.inf if cutoff is None else float(cutoff)
    inf = math.inf

    prev = [inf] * (nb + 1)
    prev[0] = 0.0
    truncated = False
    cost = inf

    for i in range(1, na + 1):
        jlo = max(1, i - w)
        jhi = min(nb, i + w)
        row_width = jhi - jlo + 1

        # Vectorized multichannel L1 distance for this band row.
        row_dist = (
            np.abs(a_arr[i - 1][None, :] - b_arr[jlo - 1 : jhi, :])
            .sum(axis=1)
            .tolist()
        )

        cur = [inf] * (nb + 1)
        row_has_finite = False
        row_has_nan = False
        for offset in range(row_width):
            j = jlo + offset
            frame_dist = float(row_dist[offset])
            diag = prev[j - 1]
            up = prev[j]
            left = cur[j - 1]

            best = diag
            if up < best:
                best = up
            if left < best:
                best = left

            value = frame_dist + best
            if not math.isnan(value) and value > cut:
                value = inf
            cur[j] = value

            if math.isnan(value):
                row_has_nan = True
            elif not math.isinf(value):
                row_has_finite = True

        if not row_has_finite and not row_has_nan:
            truncated = True
            break
        prev = cur

    cost = prev[nb]
    if truncated or (
        math.isinf(cost) and not math.isnan(cost) and cut != math.inf
    ):
        truncated = True
        cost = inf
    return float(cost), truncated

def pairwise_numpy_reference(
    sequences: list[Any],
    window: int | None = None,
    cutoff: float | None = None,
) -> list[list[float]]:
    """Simple sequential all-pairs NumPy reference (baseline loop)."""
    n = len(sequences)
    matrix = [[0.0] * n for _ in range(n)]
    for i in range(n):
        for j in range(i + 1, n):
            cost, _ = dtw_pair_numpy(
                sequences[i], sequences[j], window=window, cutoff=cutoff
            )
            matrix[i][j] = cost
            matrix[j][i] = cost
    return matrix
