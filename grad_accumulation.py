"""Top-level compatibility shim for the gradient accumulation component."""

from shadow_gsb.grad_accumulation import (
    CoordinatorConfig,
    GradAccumShadowCoordinator,
    GradAccumulation,
    GradAccumulationScheduler,
    MicroBatch,
    ReorderBuffer,
    StepOutcome,
    aggregate_window_gradients,
)

__all__ = [
    "CoordinatorConfig",
    "GradAccumShadowCoordinator",
    "GradAccumulation",
    "GradAccumulationScheduler",
    "MicroBatch",
    "ReorderBuffer",
    "StepOutcome",
    "aggregate_window_gradients",
]
