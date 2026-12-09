"""shadow_gsb -- coordinated gradient accumulation and decay-warmup shadow EMA.

Public entry points
------------------

* :class:`GradAccumShadowCoordinator` (aliases
  ``GradAccumulationScheduler`` / ``ShadowGradAccumCoordinator``): the main
  importable scheduling component for a CPU PyTorch training host.
* :class:`OptimizerStepClock`: single source of truth for effective optimizer
  steps.
* :class:`DecayWarmup` / :class:`DecayWarmupConfig`: monotonic adaptive warmup
  decay curve aligned to the clock.
* :class:`ShadowEMA`: shadow weight EMA updated once per effective step.
* :class:`BadBatchSkip`: real-time QC gate and skip accounting.
* :class:`ReorderBuffer` / :class:`MicroBatch`: out-of-order reassembly records.
* :class:`SingleCopyContinuousReference`: canonical continuous baseline.
* :func:`run_acceptance`: the full acceptance scenario (1e-6 equivalence,
  empty steps, shuffle, repeated checkpoint reloads, budgets).

Example
-------

>>> import torch.nn as nn
>>> from shadow_gsb import (
...     CoordinatorConfig, GradAccumShadowCoordinator, MicroBatch,
... )
>>> model = nn.Linear(4, 2)
>>> optimizer = torch.optim.SGD(model.parameters(), lr=0.01)
>>> coord = GradAccumShadowCoordinator(model, optimizer, CoordinatorConfig(window_size=4))
>>> for batch in shuffled_microbatches:  # doctest: +SKIP
...     outcomes = coord.submit(batch)
>>> report = coord.save_checkpoint("checkpoints/step.pt")
>>> coord = GradAccumShadowCoordinator.resume("checkpoints/step.pt", model, optimizer)
"""

from __future__ import annotations

from .acceptance import ACCEPTANCE_TOLERANCE, run_acceptance
from .aggregate import (
    AggregationInfo,
    aggregate_window_gradients,
    bind_gradients_to_model,
    canonical_records,
    harvest_gradients,
)
from .checkpoint import (
    CHECKPOINT_FORMAT,
    CHECKPOINT_VERSION,
    CheckpointReport,
    check_budget,
    load_state_file,
    save_state_file,
    tensor_storage_bytes,
)
from .clock import DecayWarmup, DecayWarmupConfig, OptimizerStepClock
from .coordinator import (
    CoordinatorConfig,
    CoordinatorStats,
    GradAccumShadowCoordinator,
    GradAccumulation,
    GradAccumulationScheduler,
    GradAccumulator,
    GradientAccumulationScheduler,
    ShadowGradAccumCoordinator,
    CoordinatedShadowTrainer,
)
from .ema import ShadowEMA
from .engine import StepOutcome, execute_window
from .errors import CheckpointFormatError, ConfigurationError, ShadowGSBError, WindowAssemblyError
from .records import BadBatchSkip, MicroBatch, ReorderBuffer, iter_windows
from .reference import SingleCopyContinuousReference, TrajectoryPoint

__version__ = "0.1.0"

__all__ = [
    "ACCEPTANCE_TOLERANCE",
    "AggregationInfo",
    "BadBatchSkip",
    "CHECKPOINT_FORMAT",
    "CHECKPOINT_VERSION",
    "CheckpointReport",
    "CoordinatedShadowTrainer",
    "CoordinatorConfig",
    "CoordinatorStats",
    "DecayWarmup",
    "DecayWarmupConfig",
    "GradAccumShadowCoordinator",
    "GradAccumulation",
    "GradAccumulationScheduler",
    "GradAccumulator",
    "GradientAccumulationScheduler",
    "MicroBatch",
    "OptimizerStepClock",
    "ReorderBuffer",
    "ShadowEMA",
    "ShadowGSBError",
    "ShadowGradAccumCoordinator",
    "SingleCopyContinuousReference",
    "StepOutcome",
    "TrajectoryPoint",
    "CheckpointFormatError",
    "ConfigurationError",
    "WindowAssemblyError",
    "aggregate_window_gradients",
    "bind_gradients_to_model",
    "canonical_records",
    "check_budget",
    "execute_window",
    "harvest_gradients",
    "iter_windows",
    "load_state_file",
    "run_acceptance",
    "save_state_file",
    "tensor_storage_bytes",
    "__version__",
]
