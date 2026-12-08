"""Polyline decimation alias module."""

from waveform_decimator import decimate_indices, decimate_points

decimate_polyline = decimate_indices
simplify_line = decimate_points

__all__ = ["decimate_polyline", "decimate_indices", "decimate_points",
           "simplify_line"]
