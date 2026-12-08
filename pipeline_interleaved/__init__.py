"""Interleaved 1F1B pipeline scheduling and gradient synchronization.

Self-contained, CPU-only implementation of a multi-stage interleaved
pipeline-parallel controller.  Every pipeline rank moves through three regimes:

* Warmup -- forward-only fill of the pipeline.
* 1F1B steady state -- a forward is admitted only when a backward can drain an
  activation slot, keeping resident activations bounded.
* Cooldown -- backward-only drain once every forward has been issued.

The two failure modes called out in the task are handled explicitly:

* Activation slots come from a fixed-capacity ``ActivationSlotPool`` whose size
  depends only on the stage/virtual geometry (``P * V``), never on the number
  of microbatches ``M``.  Slots are acquired/released through handles so an
  index can never be aliased or recycled while a backward still needs it.
* Every weight tensor is referenced through a ``WeightVersionRegistry`` which
  snapshots the parameter version at forward time and asserts the same version
  is installed at the matching backward.  A premature overwrite raises
  ``WeightVersionError`` instead of silently corrupting gradients.

The public entry point is ``PipelineEngine``.
"""

from .slots import ActivationSlot, ActivationSlotPool, SlotExhaustedError
from .weights import WeightVersionError, WeightVersionRegistry
from .scheduler import (
    ScheduleOp,
    PipelineSchedule,
    InterleavedScheduler,
    SchedulerDeadlockError,
)
from .chunks import ModelChunk, build_interleaved_chunks
from .engine import PipelineEngine, PipelineResult

__all__ = [
    "ActivationSlot",
    "ActivationSlotPool",
    "SlotExhaustedError",
    "WeightVersionError",
    "WeightVersionRegistry",
    "ScheduleOp",
    "PipelineSchedule",
    "InterleavedScheduler",
    "SchedulerDeadlockError",
    "ModelChunk",
    "build_interleaved_chunks",
    "PipelineEngine",
    "PipelineResult",
]
