"""Waveform-specific alias module."""

from waveform_decimator import (
    WaveformDecimator,
    decimate_indices,
    decimate_waveform,
    thin_indices,
)

decimate_waveform_indices = decimate_indices
thin_waveform = decimate_waveform

__all__ = [
    "WaveformDecimator",
    "decimate_waveform",
    "decimate_waveform_indices",
    "decimate_indices",
    "thin_indices",
]
