"""Top-level compatibility shim for ``ShadowEMA`` / ``DecayWarmup``."""

from shadow_gsb.clock import DecayWarmup, DecayWarmupConfig
from shadow_gsb.ema import ShadowEMA

__all__ = ["ShadowEMA", "DecayWarmup", "DecayWarmupConfig"]
