"""Ramer-Douglas-Peucker compatible alias module."""

from waveform_decimator import (
    decimate_indices,
    decimate_points,
    rdp_indices,
    reference_decimate_indices,
)

rdp = rdp_indices
ramer_douglas_peucker = rdp_indices
simplify = decimate_indices
simplify_polyline = decimate_points

__all__ = [
    "rdp",
    "rdp_indices",
    "ramer_douglas_peucker",
    "simplify",
    "simplify_polyline",
    "reference_decimate_indices",
]
