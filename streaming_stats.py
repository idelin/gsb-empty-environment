"""Short import path for the streaming second-order statistics module."""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from streaming_second_order import *  # noqa: F401,F403
from streaming_second_order import __all__ as __all__
from streaming_second_order import (  # noqa: F401
    CorrelationMatrix,
    DimensionMismatchError,
    InsufficientStatisticsError,
    InvalidObservationError,
    NumericalOverflowError,
    OnlineWeightedCovariance,
    StreamingCovariance,
    StreamingSecondOrderStats,
    WeightedCovarianceAccumulator,
    compute_streaming_matrices,
    jacobi_eigen_decomposition,
    psd_project,
    symmetric_eigenvalues,
)
