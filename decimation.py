"""Alias module for ``decimation`` imports."""

from waveform_decimator import decimate_indices, decimate_waveform

decimate = decimate_indices
decimate_decimation = decimate_indices

__all__ = ["decimate", "decimate_decimation", "decimate_indices",
           "decimate_waveform"]
