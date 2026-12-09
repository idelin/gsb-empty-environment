"""Compatibility module for the ``ShadowEMA`` / ``DecayWarmup`` mechanism."""

from .clock import DecayWarmup, DecayWarmupConfig
from .ema import ShadowEMA

__all__ = ["ShadowEMA", "DecayWarmup", "DecayWarmupConfig"]
