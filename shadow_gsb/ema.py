"""Shadow weight Exponential Moving Average with decay warmup.

The EMA is updated exactly once per effective optimizer step, using the decay
returned by :class:`~shadow_gsb.clock.DecayWarmup` for the clock's current
step.  It has no independent counter, so after a checkpoint reload the warmup
curve is aligned with :class:`~shadow_gsb.clock.OptimizerStepClock` by
construction.  Empty windows never call :meth:`update`.
"""

from __future__ import annotations

from typing import Any

import torch
import torch.nn as nn

from .clock import DecayWarmup, DecayWarmupConfig


class ShadowEMA:
    """Name-keyed shadow parameter tensors with EMA update."""

    def __init__(
        self,
        model: nn.Module | None = None,
        decay_config: DecayWarmupConfig | dict[str, Any] | None = None,
        *,
        decay_schedule: DecayWarmup | None = None,
    ):
        if decay_schedule is not None:
            self.schedule = decay_schedule
        else:
            self.schedule = DecayWarmup(decay_config)
        self._shadow: dict[str, torch.Tensor] = {}
        if model is not None:
            self.initialize(model)

    @property
    def config(self) -> DecayWarmupConfig:
        return self.schedule.config

    @property
    def shadow(self) -> dict[str, torch.Tensor]:
        """Live shadow tensors (name -> tensor)."""
        return self._shadow

    def initialize(self, model: nn.Module) -> "ShadowEMA":
        """Clone current model parameters as the initial shadow weights."""
        self._shadow = {
            name: parameter.detach().clone().to(memory_format=torch.contiguous_format)
            for name, parameter in model.named_parameters()
        }
        return self

    def copy_from_model(self, model: nn.Module) -> None:
        """Overwrite every shadow tensor with the current model parameters."""
        with torch.no_grad():
            for name, parameter in model.named_parameters():
                if name not in self._shadow:
                    self._shadow[name] = parameter.detach().clone()
                else:
                    self._shadow[name].copy_(parameter.detach())

    def update(
        self,
        model: nn.Module,
        step: int,
        decay: float | None = None,
    ) -> float:
        """Apply one EMA update after an effective optimizer step.

        ``shadow = decay * shadow + (1 - decay) * model``.  The exact two-op
        sequence (``mul_`` then ``add_`` with alpha) is shared with the
        reference implementation.
        """
        if decay is None:
            decay = self.schedule.decay_at(step)
        decay = float(decay)
        one_minus = 1.0 - decay
        with torch.no_grad():
            for name, parameter in model.named_parameters():
                shadow = self._shadow.get(name)
                if shadow is None:
                    self._shadow[name] = parameter.detach().clone()
                    continue
                if shadow.shape != parameter.shape:
                    raise ValueError(
                        f"Shadow shape mismatch for {name!r}: {shadow.shape} vs {parameter.shape}"
                    )
                shadow.mul_(decay)
                shadow.add_(parameter.detach(), alpha=one_minus)
        return decay

    def shadow_state_dict(self) -> dict[str, torch.Tensor]:
        return {name: tensor.detach().clone() for name, tensor in self._shadow.items()}

    def load_shadow_state_dict(self, state: dict[str, torch.Tensor]) -> None:
        loaded: dict[str, torch.Tensor] = {}
        for name, tensor in state.items():
            loaded[name] = tensor.detach().cpu().clone()
        self._shadow = loaded

    def copy_shadow_to_model(self, model: nn.Module) -> None:
        """Load shadow weights into ``model`` (e.g. for evaluation/sampling)."""
        with torch.no_grad():
            for name, parameter in model.named_parameters():
                if name not in self._shadow:
                    raise KeyError(f"No shadow tensor for parameter {name!r}")
                parameter.data.copy_(self._shadow[name].to(device=parameter.device, dtype=parameter.dtype))

    def max_abs_diff(self, model: nn.Module) -> float:
        """Maximum absolute difference between shadow and live parameters."""
        worst = 0.0
        with torch.no_grad():
            for name, parameter in model.named_parameters():
                shadow = self._shadow.get(name)
                if shadow is None:
                    continue
                worst = max(
                    worst,
                    float((shadow.to(parameter.device, parameter.dtype) - parameter.detach()).abs().max().item()),
                )
        return worst

    def tensor_bytes(self) -> int:
        return sum(tensor.numel() * tensor.element_size() for tensor in self._shadow.values())

    def state_dict(self) -> dict[str, Any]:
        return {
            "schedule": self.schedule.state_dict(),
            "shadow": {name: tensor.detach().cpu().clone() for name, tensor in self._shadow.items()},
        }

    def load_state_dict(self, state: dict[str, Any]) -> None:
        if "schedule" in state:
            self.schedule = DecayWarmup.from_state_dict(state["schedule"])
        self.load_shadow_state_dict(state["shadow"])
