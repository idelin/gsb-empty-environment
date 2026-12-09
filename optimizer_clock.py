"""Top-level compatibility shim for ``OptimizerStepClock`` / ``DecayWarmup``."""

from shadow_gsb.clock import DecayWarmup, DecayWarmupConfig, OptimizerStepClock

__all__ = ["OptimizerStepClock", "DecayWarmup", "DecayWarmupConfig"]
