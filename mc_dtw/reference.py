"""Canonical pure-Python reference semantics for multichannel banded DTW.

This module is the semantic oracle for the native C extension
(:mod:`mc_dtw._native`).  The C kernel in ``native/dtw_kernel.inl`` is a
line-for-line port of the row recurrence below; tests compare costs,
truncation flags and full alignment paths between the two implementations.

Contract (shared with the C kernel and the public API):

* Inputs are float sequences shaped ``(length, channels)`` with the same
  channel count for a pair.  Frame distance is the channel-ordered sum of
  absolute differences (L1), accumulated in IEEE float64.
* ``window`` is the symmetric Sakoe-Chiba offset cap ``w``: cell
  ``(i, j)`` in 0-based frame coordinates is admissible iff
  ``|i - j| <= w``.  ``None`` means the unconstrained grid.
* Zero-length sequences, zero channels, negative windows and
  ``w < |len(a) - len(b)|`` (endpoint unreachable inside the band) raise
  :class:`ValueError`.
* ``cutoff`` is an inclusive accumulated-cost truncation threshold.
  Non-NaN cell costs strictly greater than ``cutoff`` are pruned to
  ``+inf``; a row with no finite and no NaN cell triggers early abandon.
  A truncated pair returns cost ``+inf``, ``truncated=True`` and
  ``path=None``.  ``None``/``math.inf`` disables truncation.
* Tie priority for path reconstruction is fixed: diagonal predecessor
  ``(i-1, j-1)`` first, then up ``(i-1, j)`` (advance A), then left
  ``(i, j-1)`` (advance B).  Selection is an ordered scan with strict
  ``<`` replacement, which also defines deterministic NaN handling.
* NaN frame costs propagate to the endpoint cost; ``+/-Inf`` frame
  distances yield infinite costs (with the usual ``inf - inf = NaN``).
"""
from __future__ import annotations

import math
import operator
from dataclasses import dataclass
from typing import Any, Sequence

__all__ = [
    "ReferenceResult",
    "resolve_window",
    "validate_pair",
    "dtw_pair_reference",
    "dtw_distance_reference",
    "dtw_path_reference",
    "pairwise_reference",
]


@dataclass(frozen=True)
class ReferenceResult:
    """Result of a reference DTW pair computation."""

    cost: float
    path: tuple[tuple[int, int], ...] | None
    truncated: bool


def resolve_window(window: int | None, na: int, nb: int) -> int:
    """Normalize and validate the symmetric window offset cap."""
    if window is None:
        return max(na, nb) - 1
    if isinstance(window, bool):
        raise TypeError("window must be an integer, not bool")
    try:
        w = operator.index(window)
    except TypeError as exc:  # pragma: no cover - defensive
        raise TypeError("window must be an integer offset cap") from exc
    if w < 0:
        raise ValueError("window must be non-negative")
    if w < abs(na - nb):
        raise ValueError(
            f"window={w} is smaller than the endpoint length gap "
            f"{abs(na - nb)}; no alignment path stays inside the "
            "symmetric band"
        )
    return w


def validate_pair(a: Any, b: Any) -> tuple[int, int, int]:
    """Validate two 2-D sequences and return ``(len_a, len_b, channels)``."""
    try:
        na = len(a)
        nb = len(b)
    except TypeError as exc:
        raise TypeError("sequences must be sized (length, channels) arrays") from exc
    if na == 0 or nb == 0:
        raise ValueError("DTW sequences must be non-empty (length >= 1)")
    try:
        ca = len(a[0])
        cb = len(b[0])
    except (TypeError, IndexError) as exc:
        raise ValueError("each sequence frame must be a non-empty channel vector") from exc
    if ca == 0 or cb == 0:
        raise ValueError("DTW sequences must have at least one channel")
    if ca != cb:
        raise ValueError(
            f"channel count mismatch: sequence A has {ca} channels, B has {cb}"
        )
    return na, nb, ca


def _frame_distance(a_frame: Any, b_frame: Any, channels: int) -> float:
    total = 0.0
    for c in range(channels):
        diff = float(a_frame[c]) - float(b_frame[c])
        total += math.fabs(diff)
    return total


def _backtrack(direction: list[list[int]], na: int, nb: int) -> tuple[tuple[int, int], ...]:
    pi, pj = na, nb
    path: list[tuple[int, int]] = []
    while pi >= 1 and pj >= 1:
        path.append((pi - 1, pj - 1))
        code = direction[pi][pj]
        if code == 0:  # diagonal
            pi -= 1
            pj -= 1
        elif code == 1:  # up: advance sequence A
            pi -= 1
        else:  # left: advance sequence B
            pj -= 1
    path.reverse()
    return tuple(path)


def dtw_pair_reference(
    a: Any,
    b: Any,
    window: int | None = None,
    cutoff: float | None = None,
    return_path: bool = True,
) -> ReferenceResult:
    """Compute the canonical banded DTW result for one pair."""
    na, nb, channels = validate_pair(a, b)
    w = resolve_window(window, na, nb)
    cut = math.inf if cutoff is None else float(cutoff)
    inf = math.inf

    dp = [[inf] * (nb + 1) for _ in range(na + 1)]
    direction: list[list[int]] | None = (
        [[255] * (nb + 1) for _ in range(na + 1)] if return_path else None
    )
    dp[0][0] = 0.0

    truncated = False
    for i in range(1, na + 1):
        jlo = max(1, i - w)
        jhi = min(nb, i + w)
        row_has_finite = False
        row_has_nan = False
        a_frame = a[i - 1]
        for j in range(jlo, jhi + 1):
            frame_dist = _frame_distance(a_frame, b[j - 1], channels)

            diag = dp[i - 1][j - 1]
            up = dp[i - 1][j]
            left = dp[i][j - 1]

            # Fixed-priority ordered scan: diag, up, left with strict "<".
            best = diag
            code = 0
            if up < best:
                best = up
                code = 1
            if left < best:
                best = left
                code = 2

            value = frame_dist + best
            if direction is not None:
                direction[i][j] = code

            stored = value
            if not math.isnan(value) and value > cut:
                stored = inf
            dp[i][j] = stored

            if math.isnan(stored):
                row_has_nan = True
            elif not math.isinf(stored):
                row_has_finite = True

        if not row_has_finite and not row_has_nan:
            truncated = True
            break

    cost = dp[na][nb]
    if truncated or (
        math.isinf(cost) and not math.isnan(cost) and cut != math.inf
    ):
        truncated = True
        cost = inf

    path = None
    if return_path and not truncated and not math.isnan(cost):
        assert direction is not None
        path = _backtrack(direction, na, nb)

    return ReferenceResult(cost=cost, path=path, truncated=truncated)


def dtw_distance_reference(
    a: Any,
    b: Any,
    window: int | None = None,
    cutoff: float | None = None,
) -> float:
    """Return only the canonical DTW cost for one pair."""
    return dtw_pair_reference(
        a, b, window=window, cutoff=cutoff, return_path=False
    ).cost


def dtw_path_reference(
    a: Any,
    b: Any,
    window: int | None = None,
    cutoff: float | None = None,
) -> tuple[tuple[int, int], ...]:
    """Return the canonical fixed-priority alignment path."""
    result = dtw_pair_reference(
        a, b, window=window, cutoff=cutoff, return_path=True
    )
    if result.path is None:
        raise ValueError(
            "reference DTW result has no path (cutoff early-abandon or "
            "non-finite cost)"
        )
    return result.path


def pairwise_reference(
    sequences: Sequence[Any],
    window: int | None = None,
    cutoff: float | None = None,
    return_paths: bool = False,
) -> tuple[list[list[float]], list[list[bool]], list[list[Any]] | None]:
    """Canonical all-pairs reference over a batch of 2-D sequences.

    Returns ``(cost_matrix, truncated_matrix, paths_matrix_or_None)`` with
    square ``N x N`` matrices.  Costs are computed for unordered pairs and
    mirrored; when ``return_paths`` is true every ordered pair is computed
    so lower-triangle paths match a direct ``(b, a)`` call.
    """
    sequences = list(sequences)
    n = len(sequences)
    costs = [[0.0] * n for _ in range(n)]
    truncated = [[False] * n for _ in range(n)]
    paths: list[list[Any]] | None = (
        [[None] * n for _ in range(n)] if return_paths else None
    )

    if return_paths:
        for i in range(n):
            for j in range(n):
                result = dtw_pair_reference(
                    sequences[i], sequences[j],
                    window=window, cutoff=cutoff, return_path=True,
                )
                costs[i][j] = result.cost
                truncated[i][j] = result.truncated
                if paths is not None:
                    paths[i][j] = result.path
    else:
        for i in range(n):
            result_diag = dtw_pair_reference(
                sequences[i], sequences[i],
                window=window, cutoff=cutoff, return_path=False,
            )
            costs[i][i] = result_diag.cost
            truncated[i][i] = result_diag.truncated
            for j in range(i + 1, n):
                result = dtw_pair_reference(
                    sequences[i], sequences[j],
                    window=window, cutoff=cutoff, return_path=False,
                )
                costs[i][j] = result.cost
                costs[j][i] = result.cost
                truncated[i][j] = result.truncated
                truncated[j][i] = result.truncated
    return costs, truncated, paths
