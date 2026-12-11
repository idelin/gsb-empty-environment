"""CPU distributed BF16/FP32 master-weight stepping primitives."""

from ._dist import (
    all_reduce_mean,
    all_reduce_sum,
    reduce_overflow,
    reduce_overflow_and_count,
)
from .accumulator import (
    DistributedGradientAccumulator,
    MixedPrecisionGradientAccumulator,
)
from .scale import (
    BF16GradScaler,
    DistributedGradScaler,
    GradScaler,
    ScaleState,
    SynchronizedGradScaler,
)
from .stepper import (
    BF16MasterWeightOptimizer,
    BF16MasterWeightStepper,
    BF16DistributedOptimizer,
    BF16DistributedStepper,
    DistributedAMP,
    DistributedBF16Optimizer,
    DistributedBF16Stepper,
    DistributedMixedPrecisionOptimizer,
    DistributedMixedPrecisionStep,
    DistributedMixedPrecisionStepper,
    DistributedMixedPrecisionTrainer,
    MixedPrecisionDistributedTrainer,
    MixedPrecisionStepper,
    ReferenceMixedPrecisionStepper,
    SingleProcessReference,
)


__version__ = "0.1.0"


__all__ = [
    "BF16GradScaler",
    "BF16MasterWeightOptimizer",
    "BF16MasterWeightStepper",
    "BF16DistributedOptimizer",
    "BF16DistributedStepper",
    "DistributedAMP",
    "DistributedBF16Optimizer",
    "DistributedBF16Stepper",
    "DistributedGradientAccumulator",
    "DistributedGradScaler",
    "DistributedMixedPrecisionOptimizer",
    "DistributedMixedPrecisionStep",
    "DistributedMixedPrecisionStepper",
    "DistributedMixedPrecisionTrainer",
    "GradScaler",
    "MixedPrecisionGradientAccumulator",
    "MixedPrecisionDistributedTrainer",
    "MixedPrecisionStepper",
    "ReferenceMixedPrecisionStepper",
    "ScaleState",
    "SynchronizedGradScaler",
    "SingleProcessReference",
    "all_reduce_mean",
    "all_reduce_sum",
    "reduce_overflow",
    "reduce_overflow_and_count",
]
