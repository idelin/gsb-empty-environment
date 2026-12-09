"""Compatibility module for the ``OptimizerStepClock`` / ``DecayWarmup`` names."""

from .clock import DecayWarmup, DecayWarmupConfig, OptimizerStepClock

__all__ = ["OptimizerStepClock", "DecayWarmup", "DecayWarmupConfig"]
