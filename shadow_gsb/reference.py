"""Single-copy continuous training baseline.

This is the canonical reference the coordinated path must match: a single
replica consuming the exact same microbatch records in strict canonical order
(window id ascending, slot ascending), with bad slots skipped and every
complete window producing at most one optimizer step.  It reuses
:func:`shadow_gsb.engine.execute_window`, i.e. the identical aggregation,
optimizer and EMA operation sequence as the coordinator.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any

import torch.nn as nn

from .clock import DecayWarmupConfig, OptimizerStepClock
from .coordinator import CoordinatorConfig
from .ema import ShadowEMA
from .engine import StepOutcome, execute_window
from .records import MicroBatch


@dataclass
class TrajectoryPoint:
    step: int
    decay: float | None
    outcome: StepOutcome
    main_params: dict[str, Any] = field(default_factory=dict)
    shadow_params: dict[str, Any] = field(default_factory=dict)


class SingleCopyContinuousReference:
    """Runs the canonical stream without sharding, reordering or restarts."""

    def __init__(
        self,
        model: nn.Module,
        optimizer: Any,
        config: CoordinatorConfig | DecayWarmupConfig | dict[str, Any] | None = None,
    ):
        if config is None:
            config = CoordinatorConfig()
        if isinstance(config, DecayWarmupConfig):
            self.config = CoordinatorConfig(
                ema_decay_max=config.decay_max,
                ema_decay_start=config.decay_start,
                ema_warmup_steps=config.warmup_steps,
                ema_mode=config.mode,
                ema_classic_offset=config.classic_denominator_offset,
            )
        elif isinstance(config, dict):
            if "window_size" in config or "weight_mode" in config:
                self.config = CoordinatorConfig.from_dict(config)
            else:
                ema_cfg = DecayWarmupConfig.from_dict(config)
                self.config = CoordinatorConfig(
                    ema_decay_max=ema_cfg.decay_max,
                    ema_decay_start=ema_cfg.decay_start,
                    ema_warmup_steps=ema_cfg.warmup_steps,
                    ema_mode=ema_cfg.mode,
                    ema_classic_offset=ema_cfg.classic_denominator_offset,
                )
        elif isinstance(config, CoordinatorConfig):
            self.config = config
        else:
            raise TypeError(f"Unsupported config type {type(config)!r}")
        self.config.validate()

        self.model = model
        self.optimizer = optimizer
        self.clock = OptimizerStepClock()
        self.ema = ShadowEMA(model, self.config.ema_config())
        self.outcomes: list[StepOutcome] = []
        self.trajectory: list[TrajectoryPoint] = []

    def _snapshot(self, outcome: StepOutcome) -> TrajectoryPoint:
        import torch

        main_params = {
            name: parameter.detach().clone()
            for name, parameter in self.model.named_parameters()
        }
        shadow_params = {
            name: tensor.detach().clone() for name, tensor in self.ema.shadow.items()
        }
        return TrajectoryPoint(
            step=outcome.step,
            decay=outcome.decay,
            outcome=outcome,
            main_params=main_params,
            shadow_params=shadow_params,
        )

    def run_window(self, records: list[MicroBatch], window_id: int | None = None) -> StepOutcome:
        """Run one canonical window and record a trajectory point on steps."""
        outcome = execute_window(
            records,
            weight_mode=self.config.weight_mode,
            clock=self.clock,
            ema=self.ema,
            model=self.model,
            optimizer=self.optimizer,
            window_id=window_id,
        )
        self.outcomes.append(outcome)
        if outcome.kind == "optimizer_step":
            self.trajectory.append(self._snapshot(outcome))
        return outcome

    def run_stream(self, windows: list[list[MicroBatch]]) -> list[StepOutcome]:
        """Run windows in the given canonical order."""
        for index, window_records in enumerate(windows):
            window_id = window_records[0].window_id if window_records else index
            self.run_window(window_records, window_id=window_id)
        return list(self.outcomes)

    def decay_sequence(self) -> list[float]:
        return [point.decay for point in self.trajectory if point.decay is not None]
