"""Deterministic, replica-synchronized exponential loss scaling."""

from __future__ import annotations

import math
from typing import Any, Mapping, Optional

import torch
import torch.distributed as dist

from ._dist import broadcast_cpu_tensor, reduce_overflow, world_size


class ScaleState:
    """The scale schedule used by both the scaler and the main stepper.

    The schedule intentionally mirrors the useful part of PyTorch's
    ``GradScaler``: one update per optimizer-step attempt, a single backoff for
    an overflow (even if many replicas/micro-batches overflowed), and growth
    only after ``growth_interval`` consecutive successful steps.
    """

    def __init__(
        self,
        initial_scale: float = 65536.0,
        growth_factor: float = 2.0,
        backoff_factor: float = 0.5,
        growth_interval: int = 2000,
        min_scale: float = 1.0,
        max_scale: float = 2.0**30,
    ) -> None:
        initial_scale = float(initial_scale)
        growth_factor = float(growth_factor)
        backoff_factor = float(backoff_factor)
        min_scale = float(min_scale)
        max_scale = float(max_scale)
        growth_interval = int(growth_interval)

        if not math.isfinite(initial_scale) or initial_scale <= 0.0:
            raise ValueError("initial_scale must be finite and positive")
        if not math.isfinite(growth_factor) or growth_factor <= 1.0:
            raise ValueError("growth_factor must be finite and greater than one")
        if not math.isfinite(backoff_factor) or not (0.0 < backoff_factor < 1.0):
            raise ValueError("backoff_factor must be finite and in (0, 1)")
        if growth_interval < 1:
            raise ValueError("growth_interval must be at least one")
        if min_scale <= 0.0 or max_scale < min_scale:
            raise ValueError("require 0 < min_scale <= max_scale")

        self.initial_scale = initial_scale
        self.growth_factor = growth_factor
        self.backoff_factor = backoff_factor
        self.growth_interval = growth_interval
        self.min_scale = min_scale
        self.max_scale = max_scale
        self.scale = min(max(initial_scale, min_scale), max_scale)
        self.growth_tracker = 0

    def on_success(self) -> float:
        self.growth_tracker += 1
        if self.growth_tracker >= self.growth_interval:
            self.scale = min(self.max_scale, self.scale * self.growth_factor)
            self.growth_tracker = 0
        return self.scale

    def on_overflow(self) -> float:
        self.scale = max(self.min_scale, self.scale * self.backoff_factor)
        self.growth_tracker = 0
        return self.scale

    def state_dict(self) -> dict[str, float | int]:
        return {
            "scale": self.scale,
            "growth_tracker": self.growth_tracker,
        }

    def load_state_dict(self, state: Mapping[str, Any]) -> None:
        if "scale" in state:
            new_scale = float(state["scale"])
            if not math.isfinite(new_scale) or new_scale <= 0.0:
                raise ValueError("saved scale must be finite and positive")
            self.scale = min(max(new_scale, self.min_scale), self.max_scale)
        if "growth_tracker" in state:
            self.growth_tracker = max(0, int(state["growth_tracker"]))


def _iter_grads(optimizer: torch.optim.Optimizer):
    for group in optimizer.param_groups:
        for param in group["params"]:
            if param.grad is not None:
                yield param.grad


class SynchronizedGradScaler:
    """A CPU/PyTorch ``GradScaler`` whose skip decision is global.

    This is the low-level scaler. The higher-level
    :class:`~mpdist.DistributedMixedPrecisionStepper` also exposes the same
    behavior while managing BF16 working weights and FP32 master weights.
    """

    def __init__(
        self,
        initial_scale: float = 65536.0,
        growth_factor: float = 2.0,
        backoff_factor: float = 0.5,
        growth_interval: int = 2000,
        min_scale: float = 1.0,
        max_scale: float = 2.0**30,
        process_group: Optional[dist.ProcessGroup] = None,
        enabled: bool = True,
        sync_initial_scale: bool = True,
        **kwargs: Any,
    ) -> None:
        if "init_scale" in kwargs:
            initial_scale = kwargs.pop("init_scale")
        if "loss_scale" in kwargs:
            initial_scale = kwargs.pop("loss_scale")
        if "scale" in kwargs:
            initial_scale = kwargs.pop("scale")
        if "group" in kwargs:
            process_group = kwargs.pop("group")
        if "pg" in kwargs:
            process_group = kwargs.pop("pg")
        if kwargs:
            unknown = ", ".join(sorted(kwargs))
            raise TypeError(f"unexpected keyword argument(s): {unknown}")

        self.enabled = bool(enabled)
        self.process_group = process_group
        self._state = ScaleState(
            initial_scale=initial_scale,
            growth_factor=growth_factor,
            backoff_factor=backoff_factor,
            growth_interval=growth_interval,
            min_scale=min_scale,
            max_scale=max_scale,
        )
        self.growth_factor = self._state.growth_factor
        self.backoff_factor = self._state.backoff_factor
        self.growth_interval = self._state.growth_interval
        self.min_scale = self._state.min_scale
        self.max_scale = self._state.max_scale
        self._unscaled = False
        self._found_inf = False
        self._pending_update = False
        self._last_step_applied = True

        if self.enabled and sync_initial_scale and world_size(process_group) > 1:
            initial = torch.tensor([self._state.scale], dtype=torch.float64)
            broadcast_cpu_tensor(initial, group=process_group)
            self._state.scale = float(initial.item())

    @property
    def current_scale(self) -> float:
        return self._state.scale

    @property
    def scale_factor(self) -> float:
        return self._state.scale

    @property
    def scale_value(self) -> float:
        return self._state.scale

    def set_scale(self, value: float) -> None:
        self._state.scale = min(
            self._state.max_scale,
            max(self._state.min_scale, float(value)),
        )

    @property
    def found_inf(self) -> bool:
        return self._found_inf

    @property
    def last_step_applied(self) -> bool:
        return self._last_step_applied

    def get_scale(self) -> float:
        return self._state.scale

    @property
    def growth_tracker(self) -> int:
        return self._state.growth_tracker

    def scale_loss(self, loss: torch.Tensor) -> torch.Tensor:
        if not self.enabled:
            return loss
        return loss * self._state.scale

    def scale(self, loss: torch.Tensor) -> torch.Tensor:
        return self.scale_loss(loss)

    def unscale_(self, optimizer: torch.optim.Optimizer) -> None:
        if not self.enabled:
            return
        inv_scale = 1.0 / self._state.scale
        self._found_inf = False
        for grad in _iter_grads(optimizer):
            if not bool(torch.isfinite(grad).all().item()):
                self._found_inf = True
            grad.mul_(inv_scale)
        self._unscaled = True

    def step(
        self,
        optimizer: torch.optim.Optimizer,
        closure: Optional[Any] = None,
        *,
        found_inf: Optional[bool] = None,
    ) -> bool:
        local_inf = self._found_inf if found_inf is None else bool(found_inf)
        if not self._unscaled:
            for grad in _iter_grads(optimizer):
                if not bool(torch.isfinite(grad).all().item()):
                    local_inf = True
                    break

        overflow = reduce_overflow(local_inf, group=self.process_group)
        self._found_inf = overflow
        self._unscaled = False
        self._pending_update = True
        if overflow:
            self._last_step_applied = False
            return False

        if closure is None:
            optimizer.step()
        else:
            optimizer.step(closure)
        self._last_step_applied = True
        return True

    def update(self) -> Optional[float]:
        if not self.enabled:
            return None
        if self._pending_update or self._found_inf:
            if self._found_inf:
                self._state.on_overflow()
            elif self._last_step_applied:
                self._state.on_success()
        else:
            self._state.on_success()
        self._pending_update = False
        self._found_inf = False
        self._unscaled = False
        return self._state.scale

    def state_dict(self) -> dict[str, Any]:
        state = self._state.state_dict()
        state.update(
            {
                "enabled": self.enabled,
                "found_inf": self._found_inf,
                "last_step_applied": self._last_step_applied,
            }
        )
        return state

    def load_state_dict(self, state: Mapping[str, Any]) -> None:
        self._state.load_state_dict(state)
        if "enabled" in state:
            self.enabled = bool(state["enabled"])
        self._found_inf = bool(state.get("found_inf", False))
        self._last_step_applied = bool(state.get("last_step_applied", True))


GradScaler = SynchronizedGradScaler
DistributedGradScaler = SynchronizedGradScaler
BF16GradScaler = SynchronizedGradScaler


__all__ = [
    "BF16GradScaler",
    "DistributedGradScaler",
    "GradScaler",
    "ScaleState",
    "SynchronizedGradScaler",
]
