"""mc_dtw: batch variable-length multichannel elastic matching (DTW).

Public entry points:

* :func:`mc_dtw.dtw_pair` / :func:`mc_dtw.dtw_distance` /
  :func:`mc_dtw.dtw_path` -- one pair with cost and fixed-priority path.
* :func:`mc_dtw.pairwise_distances` / :func:`mc_dtw.pairwise_costs` /
  :func:`mc_dtw.batch_dtw` -- all-pairs batch matrices.
* :mod:`mc_dtw.reference` -- the pure-Python semantic oracle.
* :mod:`mc_dtw.numpy_ref` -- the NumPy-vectorized performance baseline.
* ``python benchmark.py`` -- the 500 x 800 x 16 all-pairs gate.

The C extension ``mc_dtw._native`` implements the DTW recurrence and
early-abandon hotspot against ``Py_buffer`` inputs with no third-party
runtime dependency.  Build it in place with
``python setup.py build_ext --inplace`` (or run ``python verify.py``).
"""
from __future__ import annotations

from .api import (
    DTWResult,
    DTWTruncatedError,
    PairwiseResult,
    all_pairs_dtw,
    batch_dtw,
    default_threads,
    dtw,
    dtw_distance,
    dtw_pair,
    dtw_path,
    native_available,
    pairwise_costs,
    pairwise_distances,
)
from . import reference

__version__ = "0.1.0"

__all__ = [
    "__version__",
    "DTWResult",
    "DTWTruncatedError",
    "PairwiseResult",
    "reference",
    "dtw_pair",
    "dtw",
    "dtw_distance",
    "dtw_path",
    "pairwise_distances",
    "pairwise_costs",
    "batch_dtw",
    "all_pairs_dtw",
    "native_available",
    "default_threads",
]
