"""Stable API facade for waveform decimation hosts."""

from waveform_decimator import (
    WaveformDecimator,
    decimate_indices,
    decimate_waveform,
    native_available,
    rdp_indices,
)

__all__ = [
    "WaveformDecimator",
    "decimate_indices",
    "decimate_waveform",
    "native_available",
    "rdp_indices",
]
