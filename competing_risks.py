"""Compatibility alias for :mod:`competing_risk`.

The canonical implementation is ``competing_risk.py``.  This module lets
hosts use the plural module name ``competing_risks`` as well.
"""

from competing_risk import *  # noqa: F401,F403
from competing_risk import __all__ as __all__
from competing_risk import (  # noqa: F401
    AnalysisResult,
    CauseStepTable,
    CompetingRiskAnalyzer,
    CompetingRiskError,
    CompetingRiskStream,
    GrayTestResult,
    ValidationError,
    analyze,
    analyze_arrays,
    analyze_records,
    chi2_sf,
    cuminc,
    gray_test,
)

__version__ = "1.0.0"
