"""Task-id alias package: re-exports the full ``shadow_gsb`` public API."""

from shadow_gsb import *  # noqa: F401,F403
from shadow_gsb import __all__ as _shadow_gsb_all

__all__ = list(_shadow_gsb_all)

__version__ = "0.1.0"

# Explicitly surface the headline mechanism names for id-based importers.
from shadow_gsb import (  # noqa: E402
    BadBatchSkip,
    DecayWarmup,
    GradAccumulation,
    OptimizerStepClock,
    ShadowEMA,
)
