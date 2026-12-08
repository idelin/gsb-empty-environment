"""Convenient top-level entry point for the GSB waveform task."""

from waveform_decimator import (
    WaveformDecimator,
    decimate,
    decimate_indices,
    decimate_points,
    decimate_waveform,
    native_available,
    perpendicular_decimate,
    rdp_indices,
    reference_decimate_indices,
    thin_indices,
)

__all__ = [
    "WaveformDecimator",
    "decimate",
    "decimate_indices",
    "decimate_points",
    "decimate_waveform",
    "native_available",
    "perpendicular_decimate",
    "rdp_indices",
    "reference_decimate_indices",
    "thin_indices",
]
