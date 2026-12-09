"""Nested activation recomputation with deterministic cross-shard RNG."""

from .acceptance import CorrectnessConfig, run_all, run_correctness_matrix
from .benchmark import PerformanceConfig, run_performance_check
from .checkpoint import (
    CheckpointProfile,
    NestedCheckpointRunner,
    NestedCheckpointing,
    checkpoint_call,
)
from .engine import (
    ExecutionPlan,
    MicroBatchPlan,
    StepResult,
    compare_step_results,
    make_execution_plan,
    run_plan,
)
from .memory import SavedActivationMeter
from .model import CoordinatedDropout, NestedResidualNetwork, ResidualBlock, StochasticDepth
from .rng import (
    RNGCoordinator,
    RNGKey,
    RNGStateCoordinator,
    RNGStateSnapshot,
    RNGStream,
    stable_seed,
)

__version__ = "0.1.0"

__all__ = [
    "CheckpointProfile",
    "CorrectnessConfig",
    "CoordinatedDropout",
    "ExecutionPlan",
    "MicroBatchPlan",
    "NestedCheckpointRunner",
    "NestedCheckpointing",
    "NestedResidualNetwork",
    "PerformanceConfig",
    "RNGCoordinator",
    "RNGKey",
    "RNGStateCoordinator",
    "RNGStateSnapshot",
    "RNGStream",
    "ResidualBlock",
    "SavedActivationMeter",
    "StepResult",
    "StochasticDepth",
    "checkpoint_call",
    "compare_step_results",
    "make_execution_plan",
    "run_all",
    "run_correctness_matrix",
    "run_performance_check",
    "run_plan",
    "stable_seed",
]
