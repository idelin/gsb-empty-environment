"""Compatibility module for gradient accumulation coordination."""

from .aggregate import WeightMode, aggregate_window_gradients
from .coordinator import (
    CoordinatorConfig,
    GradAccumShadowCoordinator,
    GradAccumulation,
    GradAccumulationScheduler,
)
from .engine import StepOutcome
from .records import ReorderBuffer, MicroBatch

__all__ = [
    "GradAccumShadowCoordinator",
    "GradAccumulation",
    "GradAccumulationScheduler",
    "CoordinatorConfig",
    "ReorderBuffer",
    "MicroBatch",
    "StepOutcome",
    "WeightMode",
    "aggregate_window_gradients",
]
