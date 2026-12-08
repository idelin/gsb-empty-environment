"""Alias module for hosts importing ``waveform_decimation``."""

from waveform_decimator import *  # noqa: F401,F403
from waveform_decimator import (
    decimate_indices,
    decimate_waveform,
    rdp_indices,
)

decimate_waveform_thinning = decimate_indices
thin_waveform = decimate_waveform
rdp_decimate = rdp_indices
