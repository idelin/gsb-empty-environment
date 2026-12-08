"""Public Python API for batch multichannel elastic matching (DTW).

The hot path is the CPython C extension :mod:`mc_dtw._native`, which reads
sequence buffers through ``Py_buffer`` (zero-copy for NumPy/``array``
buffers) and runs the banded DTW kernel with cutoff early-abandon and a
pthread-parallel all-pairs batch loop.  If the extension has not been built,
the API transparently falls back to the exact pure-Python reference so the
package remains importable; the benchmark and verification scripts build the
extension first.
"""
from __future__ import annotations

import math
import operator
import os
from array import array
from dataclasses import dataclass, field
from typing import Any, Sequence

from . import reference as _reference

try:  # pragma: no cover - exercised by the build/verification flow
    from . import _native as _native

    NATIVE_AVAILABLE = True
    NATIVE_BUILD_ERROR: BaseException | None = None
except Exception as exc:  # ImportError (not built) or ABI mismatch
    _native = None  # type: ignore[assignment]
    NATIVE_AVAILABLE = False
    NATIVE_BUILD_ERROR = exc

__all__ = [
    "DTWResult",
    "PairwiseResult",
    "DTWTruncatedError",
    "dtw_pair",
    "dtw",
    "dtw_distance",
    "dtw_path",
    "pairwise_distances",
    "pairwise_costs",
    "batch_dtw",
    "all_pairs_dtw",
    "native_available",
    "default_threads",
]


class DTWTruncatedError(ValueError):
    """Raised when a path is requested but cutoff early-abandon truncated it."""


@dataclass(frozen=True)
class DTWResult:
    """Result of a single multichannel DTW pair.

    Attributes:
        cost: Minimum aligned cost (IEEE float; NaN/Inf propagate).
        path: Fixed-priority alignment as ``((a_frame, b_frame), ...)`` in
            alignment order, or ``None`` when unavailable (truncated or
            non-finite result).
        truncated: True when the cutoff proved the optimum exceeds the
            threshold and the returned cost is the ``+inf`` sentinel.
    """

    cost: float
    path: tuple[tuple[int, int], ...] | None
    truncated: bool

    @property
    def distance(self) -> float:
        return self.cost


@dataclass
class PairwiseResult:
    """All-pairs result for a batch of same-channel-count sequences."""

    costs: list[list[float]]
    truncated: list[list[bool]]
    paths: list[list[tuple[tuple[int, int], ...] | None]] | None = field(
        default=None
    )
    n: int = 0
    channels: int = 0

    def to_numpy(self, dtype: Any = None) -> Any:
        """Return the cost matrix as a NumPy array (requires NumPy)."""
        import numpy as np

        return np.asarray(self.costs, dtype=dtype or np.float64)


def native_available() -> bool:
    """Whether the compiled C extension is importable."""
    return NATIVE_AVAILABLE


def default_threads() -> int:
    """Default worker count for the parallel native batch path."""
    env = os.environ.get("MCDTW_THREADS")
    if env:
        try:
            return max(1, int(env))
        except ValueError:
            pass
    try:
        cpu_count = os.cpu_count() or 1
    except Exception:  # pragma: no cover
        cpu_count = 1
    return min(8, max(1, cpu_count))


def _shape_of(sequence: Any) -> tuple[int, int]:
    if isinstance(sequence, (list, tuple)):
        if len(sequence) == 0:
            return 0, 0
        first = sequence[0]
        if isinstance(first, (list, tuple)):
            return len(sequence), len(first)
        raise ValueError(
            "each sequence must be 2-D shaped (length, channels); got a "
            "flat sequence of scalars"
        )
    memory = memoryview(sequence)
    if memory.ndim != 2:
        raise ValueError(
            "sequence buffer must be 2-D with shape (length, channels), "
            f"got ndim={memory.ndim}"
        )
    return int(memory.shape[0]), int(memory.shape[1])


def _native_buffer(sequence: Any) -> Any:
    """Return an object exposing a Py_buffer for the C kernel.

    Nested Python lists are flattened into a contiguous ``array('d')``
    (a boundary copy); NumPy arrays and other buffer-protocol objects are
    passed through untouched so the C side reads them zero-copy.
    """
    if isinstance(sequence, (list, tuple)):
        flat = array("d")
        for frame in sequence:
            flat.extend(float(value) for value in frame)
        return flat
    try:
        import numpy as np

        if isinstance(sequence, np.ndarray) and not sequence.flags.c_contiguous:
            return np.ascontiguousarray(sequence)
    except ImportError:  # NumPy is optional
        pass
    return sequence


def _cutoff_value(cutoff: float | None) -> float:
    return math.inf if cutoff is None else float(cutoff)


def dtw_pair(
    a: Any,
    b: Any,
    window: int | None = None,
    cutoff: float | None = None,
    return_path: bool = True,
) -> DTWResult:
    """Compute the exact banded multichannel DTW alignment of one pair.

    See :mod:`mc_dtw.reference` for the full contract (window reachability,
    cutoff early-abandon, tie priority and non-finite propagation).
    """
    na, nb, channels = _reference.validate_pair(a, b)
    resolved_window = _reference.resolve_window(window, na, nb)
    resolved_cutoff = _cutoff_value(cutoff)

    if NATIVE_AVAILABLE:
        cost, truncated, path = _native.pair(
            _native_buffer(a),
            _native_buffer(b),
            resolved_window,
            resolved_cutoff,
            1 if return_path else 0,
            channels,
        )
        return DTWResult(
            cost=float(cost),
            path=path if return_path else None,
            truncated=bool(truncated),
        )

    result = _reference.dtw_pair_reference(
        a,
        b,
        window=resolved_window,
        cutoff=resolved_cutoff,
        return_path=return_path,
    )
    return DTWResult(
        cost=result.cost, path=result.path, truncated=result.truncated
    )


def dtw(
    a: Any,
    b: Any,
    window: int | None = None,
    cutoff: float | None = None,
    return_path: bool = True,
) -> DTWResult:
    """Alias for :func:`dtw_pair`."""
    return dtw_pair(
        a,
        b,
        window=window,
        cutoff=cutoff,
        return_path=return_path,
    )


def dtw_distance(
    a: Any,
    b: Any,
    window: int | None = None,
    cutoff: float | None = None,
) -> float:
    """Return the minimum banded DTW cost for one pair."""
    return dtw_pair(
        a, b, window=window, cutoff=cutoff, return_path=False
    ).cost


def dtw_path(
    a: Any,
    b: Any,
    window: int | None = None,
    cutoff: float | None = None,
) -> tuple[tuple[int, int], ...]:
    """Return the fixed-priority alignment path for one pair."""
    result = dtw_pair(
        a, b, window=window, cutoff=cutoff, return_path=True
    )
    if result.path is None:
        raise DTWTruncatedError(
            "alignment path is unavailable: cutoff early-abandon or "
            "non-finite result"
        )
    return result.path


def pairwise_distances(
    sequences: Sequence[Any],
    window: int | None = None,
    cutoff: float | None = None,
    return_paths: bool = False,
    threads: int | None = None,
) -> PairwiseResult:
    """Compute all-pairs banded DTW over a batch of same-channel sequences.

    ``sequences`` is a sequence of 2-D ``(length, channels)`` float buffers
    (NumPy arrays, ``array``/``memoryview`` buffers, or nested Python
    lists).  Lengths may differ; the shared ``window`` must cover the
    largest length gap in the batch or :class:`ValueError` is raised.

    The native path evaluates unordered pairs in parallel (the cost matrix
    is mirrored); with ``return_paths=True`` every ordered pair is aligned
    and ``result.paths[i][j]`` matches a direct ``dtw_pair`` call.
    """
    batch = list(sequences)
    nseq = len(batch)
    if nseq == 0:
        raise ValueError("pairwise_distances requires at least one sequence")

    shapes = [_shape_of(sequence) for sequence in batch]
    channels = shapes[0][1]
    lengths: list[int] = []
    for index, (length, channel_count) in enumerate(shapes):
        if length <= 0 or channel_count <= 0:
            raise ValueError(
                f"sequence {index} has invalid shape ({length}, "
                f"{channel_count}); lengths and channels must be >= 1"
            )
        if channel_count != channels:
            raise ValueError(
                f"channel count mismatch at sequence {index}: expected "
                f"{channels}, got {channel_count}"
            )
        lengths.append(length)

    max_length = max(lengths)
    min_length = min(lengths)
    if window is None:
        resolved_window = max_length - 1
    else:
        if isinstance(window, bool):
            raise TypeError("window must be an integer, not bool")
        resolved_window = operator.index(window)
        if resolved_window < 0:
            raise ValueError("window must be non-negative")
        max_gap = max_length - min_length
        if resolved_window < max_gap:
            raise ValueError(
                f"window={resolved_window} is smaller than the batch length "
                f"gap {max_gap}; some pairs have no reachable alignment "
                "inside the symmetric band"
            )

    resolved_cutoff = _cutoff_value(cutoff)
    worker_count = default_threads() if threads is None else max(1, int(threads))

    if NATIVE_AVAILABLE:
        native_batch = [_native_buffer(sequence) for sequence in batch]
        costs_flat, truncated_flat, paths_flat = _native.batch(
            native_batch,
            resolved_window,
            resolved_cutoff,
            1 if return_paths else 0,
            worker_count,
            channels,
        )
        costs = [
            list(costs_flat[i * nseq : (i + 1) * nseq]) for i in range(nseq)
        ]
        truncated = [
            [
                bool(truncated_flat[i * nseq + j])
                for j in range(nseq)
            ]
            for i in range(nseq)
        ]
        paths = None
        if return_paths:
            paths = [
                list(paths_flat[i * nseq : (i + 1) * nseq])
                for i in range(nseq)
            ]
        return PairwiseResult(
            costs=costs,
            truncated=truncated,
            paths=paths,
            n=nseq,
            channels=channels,
        )

    costs, truncated, paths = _reference.pairwise_reference(
        batch,
        window=resolved_window,
        cutoff=cutoff,
        return_paths=return_paths,
    )
    return PairwiseResult(
        costs=costs,
        truncated=truncated,
        paths=paths,
        n=nseq,
        channels=channels,
    )


def pairwise_costs(
    sequences: Sequence[Any],
    window: int | None = None,
    cutoff: float | None = None,
    threads: int | None = None,
) -> list[list[float]]:
    """Return the square all-pairs cost matrix as nested Python floats."""
    return pairwise_distances(
        sequences,
        window=window,
        cutoff=cutoff,
        return_paths=False,
        threads=threads,
    ).costs


def batch_dtw(
    sequences: Sequence[Any],
    window: int | None = None,
    cutoff: float | None = None,
    return_paths: bool = False,
    threads: int | None = None,
) -> PairwiseResult:
    """Alias for :func:`pairwise_distances`."""
    return pairwise_distances(
        sequences,
        window=window,
        cutoff=cutoff,
        return_paths=return_paths,
        threads=threads,
    )


def all_pairs_dtw(
    sequences: Sequence[Any],
    window: int | None = None,
    cutoff: float | None = None,
    threads: int | None = None,
) -> list[list[float]]:
    """Alias for :func:`pairwise_costs`."""
    return pairwise_costs(
        sequences, window=window, cutoff=cutoff, threads=threads
    )
