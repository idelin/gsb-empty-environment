"""High-performance, semantically exact waveform polyline thinning.

The primary entry point is :func:`decimate_indices`.  It returns original
input indices selected by the contract's perpendicular-distance RDP rule.
"""

from __future__ import annotations

from typing import Any

from ._core import (
    decimate_indices,
    native_available,
    perpendicular_decimate,
    rdp_indices,
    reference_decimate_indices,
    thin_indices,
)

try:
    import numpy as np
except ImportError:  # pragma: no cover
    np = None  # type: ignore[assignment]


__version__ = "1.0.0"

__all__ = [
    "__version__",
    "WaveformDecimator",
    "WaveformThinner",
    "decimate_indices",
    "decimate",
    "decimate_waveform",
    "decimate_points",
    "decimate_waveform_indices",
    "native_available",
    "perpendicular_decimate",
    "perpendicular_rdp",
    "rdp",
    "rdp_indices",
    "rdp_simplify",
    "reference_decimate_indices",
    "thin",
    "thin_indices",
    "thin_waveform",
    "downsample_waveform",
    "simplify",
    "simplify_polyline",
]


def _select_sequence(sequence: Any, indices: Any) -> Any:
    if np is not None and isinstance(sequence, np.ndarray):
        return sequence[indices]
    if hasattr(sequence, "__getitem__"):
        return [sequence[int(index)] for index in indices]
    raise TypeError("selected input must support indexing")


def decimate_waveform(
    timestamps: Any,
    values: Any,
    tolerance: Any = None,
    *,
    backend: str = "auto",
    return_arrays: bool = False,
    tol: Any = None,
    epsilon: Any = None,
    eps: Any = None,
) -> Any:
    """Return selected indices, or optionally the retained ``(t, y, i)``.

    With ``return_arrays=False`` (the default) this is exactly
    :func:`decimate_indices`.  With ``return_arrays=True`` it returns
    ``(selected_timestamps, selected_values, selected_indices)``.
    """
    indices = decimate_indices(
        timestamps, values, tolerance, tol=tol, epsilon=epsilon, eps=eps,
        backend=backend)
    if not return_arrays:
        return indices
    return (
        _select_sequence(timestamps, indices),
        _select_sequence(values, indices),
        indices,
    )


def decimate_points(points: Any, tolerance: float = 0.0,
                    *, backend: str = "auto") -> Any:
    """Apply the same contract to an ``(n, 2)`` ``(timestamp, value)`` array."""
    if np is not None and isinstance(points, np.ndarray):
        if points.ndim != 2 or points.shape[1] != 2:
            raise ValueError("points must have shape (n, 2)")
        return decimate_indices(points[:, 0], points[:, 1], tolerance,
                                backend=backend)
    if hasattr(points, "__len__") and len(points) == 0:
        return decimate_indices([], [], tolerance, backend=backend)
    timestamps = [point[0] for point in points]
    values = [point[1] for point in points]
    return decimate_indices(timestamps, values, tolerance, backend=backend)


class WaveformDecimator:
    """Reusable callable wrapper for a fixed tolerance and backend."""

    def __init__(self, tolerance: float = 0.0, *, backend: str = "auto"):
        self.tolerance = tolerance
        self.backend = backend

    def indices(self, timestamps: Any, values: Any) -> Any:
        return decimate_indices(timestamps, values, self.tolerance,
                                backend=self.backend)

    def decimate(self, timestamps: Any, values: Any) -> Any:
        return self.indices(timestamps, values)

    def waveform(self, timestamps: Any, values: Any) -> Any:
        return decimate_waveform(
            timestamps, values, self.tolerance, backend=self.backend,
            return_arrays=True)

    def __call__(self, timestamps: Any, values: Any) -> Any:
        return self.indices(timestamps, values)


WaveformThinner = WaveformDecimator


# Common API spellings for hosts migrating from standalone RDP scripts.
decimate = decimate_indices
simplify = decimate_indices
rdp_simplify = decimate_indices
rdp = decimate_indices
thin = decimate_indices
perpendicular_rdp = decimate_indices
decimate_waveform_indices = decimate_indices
thin_waveform = decimate_waveform
downsample_waveform = decimate_waveform
simplify_polyline = decimate_points
