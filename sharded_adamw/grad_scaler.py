"""Dynamic loss scaling matched to :class:`sharded_adamw.ShardedAdamW`.

The scaler computes the global skip decision through the optimizer, so every
shard backs off/grows the scale identically.  No gradient or parameter tensor
is collected across shards.
"""

from __future__ import annotations

import math
from typing import Optional

import torch


class GradScaler:
    """CPU dynamic loss scaler with the usual scale/unscale/step/update API."""

    def __init__(
        self,
        init_scale: float = 65536.0,
        growth_factor: float = 2.0,
        backoff_factor: float = 0.5,
        growth_interval: int = 2000,
        enabled: bool = True,
    ) -> None:
        if growth_factor <= 1.0:
            raise ValueError("growth_factor must be > 1")
        if not 0.0 < backoff_factor < 1.0:
            raise ValueError("backoff_factor must be in (0, 1)")
        if growth_interval <= 0:
            raise ValueError("growth_interval must be positive")
        if init_scale <= 0:
            raise ValueError("init_scale must be positive")

        self._init_scale = float(init_scale)
        self._scale = float(init_scale)
        self._growth_factor = float(growth_factor)
        self._backoff_factor = float(backoff_factor)
        self._growth_interval = int(growth_interval)
        self._growth_tracker = 0
        self._enabled = bool(enabled)
        self._unscaled: set[int] = set()
        self._found_inf = False
        self._last_optimizer = None

    @property
    def enabled(self) -> bool:
        return self._enabled

    def get_scale(self) -> float:
        return self._scale if self._enabled else 1.0

    def scale(self, outputs):
        if not self._enabled:
            return outputs
        if isinstance(outputs, torch.Tensor):
            return outputs * self._scale
        return outputs * self._scale

    def unscale_(self, optimizer) -> None:
        if not self._enabled:
            return
        key = id(optimizer)
        if key in self._unscaled:
            raise RuntimeError(
                "unscale_() has already been called for this optimizer. "
                "Call update() before the next iteration."
            )
        if not hasattr(optimizer, "_unscale_gradients"):
            raise TypeError(
                "GradScaler requires a ShardedAdamW-style optimizer exposing "
                "_unscale_gradients(scale)"
            )
        optimizer._unscale_gradients(self._scale)
        self._unscaled.add(key)
        self._last_optimizer = optimizer

    def step(self, optimizer, *args, **kwargs):
        if not self._enabled:
            return optimizer.step(*args, **kwargs)

        if self._found_inf:
            # A previous optimizer in this accumulation already produced a
            # non-finite gradient; keep every optimizer in lock step.
            return None

        if id(optimizer) not in self._unscaled:
            self.unscale_(optimizer)
        result = optimizer.step(*args, **kwargs)
        self._found_inf = self._found_inf or bool(
            getattr(optimizer, "last_skip", False)
        )
        self._last_optimizer = optimizer
        return result

    def update(self, new_scale: Optional[float] = None) -> None:
        if not self._enabled:
            return

        if new_scale is not None:
            scale = float(new_scale)
            if scale <= 0:
                raise ValueError("new_scale must be positive")
            self._scale = scale
            self._growth_tracker = 0
            self._found_inf = False
            self._unscaled.clear()
            self._last_optimizer = None
            return

        # Support the explicit unscale_()/optimizer.step()/update() pattern.
        if not self._found_inf and self._last_optimizer is not None:
            self._found_inf = bool(
                getattr(self._last_optimizer, "last_skip", False)
            )

        if self._found_inf:
            self._scale *= self._backoff_factor
            if not math.isfinite(self._scale) or self._scale <= 0.0:
                self._scale = 1.0
            self._growth_tracker = 0
        else:
            self._growth_tracker += 1
            if self._growth_tracker >= self._growth_interval:
                self._scale *= self._growth_factor
                if not math.isfinite(self._scale):
                    self._scale = 1.0
                self._growth_tracker = 0

        self._found_inf = False
        self._unscaled.clear()
        self._last_optimizer = None

    def state_dict(self) -> dict:
        return {
            "scale": self._scale,
            "growth_tracker": self._growth_tracker,
            "init_scale": self._init_scale,
            "growth_factor": self._growth_factor,
            "backoff_factor": self._backoff_factor,
            "growth_interval": self._growth_interval,
        }

    def load_state_dict(self, state_dict) -> None:
        self._scale = float(state_dict.get("scale", self._init_scale))
        self._growth_tracker = int(state_dict.get("growth_tracker", 0))
        self._growth_factor = float(
            state_dict.get("growth_factor", self._growth_factor)
        )
        self._backoff_factor = float(
            state_dict.get("backoff_factor", self._backoff_factor)
        )
        self._growth_interval = int(
            state_dict.get("growth_interval", self._growth_interval)
        )
        self._found_inf = False
        self._unscaled.clear()
        self._last_optimizer = None


# Common alternate name.
DynamicLossScaler = GradScaler
