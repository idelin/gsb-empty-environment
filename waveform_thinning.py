"""Alias module for waveform thinning imports."""

from waveform_decimator import decimate_indices, thin_indices

thin_waveform_indices = decimate_indices
waveform_thin = thin_indices

__all__ = ["thin_waveform_indices", "waveform_thin", "thin_indices",
           "decimate_indices"]
