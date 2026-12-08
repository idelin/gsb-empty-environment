"""Alias module for hosts importing ``decimator``."""

from waveform_decimator import (
    WaveformDecimator,
    decimate,
    decimate_indices,
    decimate_waveform,
    rdp_indices,
)

decimate_waveform = decimate_indices
thin = decimate_indices

__all__ = [
    "WaveformDecimator",
    "decimate",
    "decimate_indices",
    "decimate_waveform",
    "rdp_indices",
    "thin",
]
