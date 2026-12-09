"""GradAccumulation + ShadowEMA coordinated scheduling component.

``GradAccumShadowCoordinator`` is the importable entry point for a CPU PyTorch
training host.  It handles:

* variable microbatch accumulation windows (fixed ``window_size`` or explicit
  per-window slot counts),
* real-time bad-batch filtering via :class:`~shadow_gsb.records.BadBatchSkip`,
* windows that are entirely bad -> empty steps (no optimizer/clock/EMA effect),
* globally consistent sample-effective-weight normalization across shards,
* out-of-order microbatch reassembly in canonical window/slot order,
* atomic full-state checkpoint save/load (model, optimizer, EMA, clock,
  schedule config, QC stats and the in-flight reorder buffer).

The numerical update path is shared with
:class:`~shadow_gsb.reference.SingleCopyContinuousReference`, so equivalence to
a single-copy continuous baseline holds by construction.
"""

from __future__ import annotations

import copy
import os
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

import torch.nn as nn

from .checkpoint import (
    CHECKPOINT_FORMAT,
    CHECKPOINT_VERSION,
    CheckpointReport,
    load_state_file,
    save_state_file,
    tensor_storage_bytes,
    validate_checkpoint_state,
)
from .clock import DecayWarmupConfig, OptimizerStepClock
from .ema import ShadowEMA
from .engine import StepOutcome, execute_window
from .errors import ConfigurationError
from .records import BadBatchSkip, MicroBatch, ReorderBuffer
from .aggregate import WeightMode


@dataclass
class CoordinatorConfig:
    """Configuration for :class:`GradAccumShadowCoordinator`."""

    #: Default number of microbatch slots per accumulation window.
    window_size: int = 4
    #: Canonical id of the first accumulation window (drain frontier start).
    start_window_id: int = 0
    #: Gradient normalization across a closed window.
    weight_mode: WeightMode = "sample_weighted"
    #: EMA decay warmup configuration (see :class:`DecayWarmupConfig`).
    ema_decay_max: float = 0.9999
    ema_decay_start: float = 0.0
    ema_warmup_steps: int = 1000
    ema_mode: str = "linear"
    ema_classic_offset: int = 0
    #: Reject duplicate sequence numbers (always counted, never double-applied).
    dedupe: bool = True

    def validate(self) -> None:
        if self.window_size <= 0:
            raise ConfigurationError(f"window_size must be positive, got {self.window_size}")
        if self.start_window_id < 0:
            raise ConfigurationError(
                f"start_window_id must be >= 0, got {self.start_window_id}"
            )
        if self.weight_mode not in ("sample_weighted", "microbatch_equal", "raw_sum"):
            raise ConfigurationError(f"Invalid weight_mode {self.weight_mode!r}")
        DecayWarmupConfig(
            decay_max=self.ema_decay_max,
            decay_start=self.ema_decay_start,
            warmup_steps=self.ema_warmup_steps,
            mode=self.ema_mode,
            classic_denominator_offset=self.ema_classic_offset,
        ).validate()

    def ema_config(self) -> DecayWarmupConfig:
        return DecayWarmupConfig(
            decay_max=self.ema_decay_max,
            decay_start=self.ema_decay_start,
            warmup_steps=self.ema_warmup_steps,
            mode=self.ema_mode,
            classic_denominator_offset=self.ema_classic_offset,
        )

    def to_dict(self) -> dict[str, Any]:
        return dict(self.__dict__)

    @classmethod
    def from_dict(cls, data: dict[str, Any]) -> "CoordinatorConfig":
        known = {f for f in cls.__dataclass_fields__}  # type: ignore[attr-defined]
        return cls(**{k: v for k, v in data.items() if k in known})


@dataclass
class CoordinatorStats:
    submitted: int = 0
    accepted: int = 0
    duplicates: int = 0
    bad_microbatches: int = 0
    closed_windows: int = 0
    optimizer_windows: int = 0
    empty_windows: int = 0
    outcomes: list[dict[str, Any]] = field(default_factory=list)

    def to_dict(self) -> dict[str, Any]:
        return {
            "submitted": self.submitted,
            "accepted": self.accepted,
            "duplicates": self.duplicates,
            "bad_microbatches": self.bad_microbatches,
            "closed_windows": self.closed_windows,
            "optimizer_windows": self.optimizer_windows,
            "empty_windows": self.empty_windows,
            "outcomes": list(self.outcomes),
        }

    def load_dict(self, state: dict[str, Any]) -> None:
        self.submitted = int(state.get("submitted", 0))
        self.accepted = int(state.get("accepted", 0))
        self.duplicates = int(state.get("duplicates", 0))
        self.bad_microbatches = int(state.get("bad_microbatches", 0))
        self.closed_windows = int(state.get("closed_windows", 0))
        self.optimizer_windows = int(state.get("optimizer_windows", 0))
        self.empty_windows = int(state.get("empty_windows", 0))
        self.outcomes = [dict(item) for item in state.get("outcomes", [])]


class GradAccumShadowCoordinator:
    """Coordinates accumulation windows, QC skips, reorder, clock and shadow EMA."""

    def __init__(
        self,
        model: nn.Module | None = None,
        optimizer: Any | None = None,
        config: CoordinatorConfig | dict[str, Any] | None = None,
        *,
        clock: OptimizerStepClock | None = None,
        ema: ShadowEMA | None = None,
        qc: BadBatchSkip | None = None,
    ):
        if config is None:
            config = CoordinatorConfig()
        elif isinstance(config, dict):
            config = CoordinatorConfig.from_dict(config)
        if not isinstance(config, CoordinatorConfig):
            raise ConfigurationError("config must be a CoordinatorConfig or mapping")
        config.validate()

        self.config = config
        self.model = model
        self.optimizer = optimizer
        self.clock = clock or OptimizerStepClock()
        self.ema = ema or ShadowEMA(decay_config=config.ema_config())
        if ema is None and model is not None:
            self.ema.initialize(model)
        self.buffer = ReorderBuffer(
            config.window_size, start_window_id=config.start_window_id
        )
        self.qc = qc or BadBatchSkip()
        self.stats = CoordinatorStats()
        self._last_report: CheckpointReport | None = None

    # ------------------------------------------------------------------ binding
    def attach(self, model: nn.Module, optimizer: Any | None = None) -> None:
        """Bind (or rebind) the model/optimizer used for updates."""
        self.model = model
        if optimizer is not None:
            self.optimizer = optimizer
        if not self.ema.shadow:
            self.ema.initialize(model)

    # ------------------------------------------------------------------- input
    def submit(self, batch: MicroBatch) -> list[StepOutcome]:
        """Ingest one (possibly out-of-order, possibly bad) microbatch.

        Returns the outcomes for any windows that become complete and are
        processed in canonical order by this call.
        """
        if not isinstance(batch, MicroBatch):
            raise ConfigurationError("submit expects a MicroBatch instance")

        adjudicated = self.qc.inspect(batch) if self.qc._predicate is not None else batch
        self.stats.submitted += 1
        if not adjudicated.valid:
            self.stats.bad_microbatches += 1
            if adjudicated.seq not in self.qc._skip_reasons:
                self.qc.mark_skipped(
                    adjudicated.seq, adjudicated.window_id, adjudicated.slot,
                    adjudicated.shard_id, adjudicated.reason or "skipped",
                    adjudicated.window_slots,
                )

        _, _, is_duplicate = self.buffer.add(adjudicated)
        if is_duplicate:
            self.stats.duplicates += 1
            return []
        self.stats.accepted += 1

        outcomes: list[StepOutcome] = []
        for records in self.buffer.drain_ready():
            outcomes.append(self._process_closed_window(records))
        return outcomes

    def report_bad(
        self,
        seq: int,
        *,
        window_id: int | None = None,
        slot: int | None = None,
        shard_id: str = "shard-0",
        reason: str = "quality_check_failed",
        window_slots: int | None = None,
    ) -> list[StepOutcome]:
        """Report a QC-rejected microbatch as a slot tombstone."""
        tombstone = self.qc.mark_skipped(
            seq, window_id, slot, shard_id, reason, window_slots
        )
        return self.submit(tombstone)

    def declare_window(self, window_id: int, expected_slots: int) -> None:
        """Pre-declare a variable-size window."""
        self.buffer.declare_window(window_id, expected_slots)

    def flush(self) -> list[StepOutcome]:
        """Drain all remaining windows at end of stream."""
        outcomes: list[StepOutcome] = []
        for records in self.buffer.flush(include_partial=True):
            outcomes.append(self._process_closed_window(records))
        return outcomes

    def process_window_direct(self, records: list[MicroBatch]) -> StepOutcome:
        """Process an already-reassembled canonical window (advanced usage)."""
        return self._process_closed_window(list(records))

    # ----------------------------------------------------------------- internal
    def _process_closed_window(self, records: list[MicroBatch]) -> StepOutcome:
        window_id = records[0].window_id if records else None
        outcome = execute_window(
            records,
            weight_mode=self.config.weight_mode,
            clock=self.clock,
            ema=self.ema,
            model=self.model,
            optimizer=self.optimizer,
            window_id=window_id,
        )
        self.stats.closed_windows += 1
        self.stats.outcomes.append(outcome.to_dict())
        if outcome.kind == "optimizer_step":
            self.stats.optimizer_windows += 1
        else:
            self.stats.empty_windows += 1
        return outcome

    # ------------------------------------------------------------- observability
    @property
    def step(self) -> int:
        return self.clock.step

    def current_decay(self) -> float:
        return self.ema.schedule.decay_at(self.clock.step)

    def memory_report(self) -> dict[str, int]:
        """Deterministic tensor-storage accounting (bytes)."""
        parameter_bytes = 0
        if self.model is not None:
            parameter_bytes = sum(
                parameter.numel() * parameter.element_size()
                for parameter in self.model.parameters()
            )
        ema_bytes = self.ema.tensor_bytes()
        buffer_bytes = self.buffer.pending_gradient_bytes()
        optimizer_bytes = 0
        if self.optimizer is not None:
            optimizer_bytes = tensor_storage_bytes(self.optimizer.state_dict().get("state", {}))
        return {
            "parameter_bytes": parameter_bytes,
            "ema_shadow_bytes": ema_bytes,
            "reorder_buffer_bytes": buffer_bytes,
            "optimizer_state_bytes": optimizer_bytes,
            "coordinator_extra_bytes": ema_bytes + buffer_bytes,
        }

    # -------------------------------------------------------------- persistence
    def state_dict(self) -> dict[str, Any]:
        return {
            "format": CHECKPOINT_FORMAT,
            "version": CHECKPOINT_VERSION,
            "config": self.config.to_dict(),
            "clock": self.clock.state_dict(),
            "ema": self.ema.state_dict(),
            "reorder": self.buffer.state_dict(),
            "qc": self.qc.state_dict(),
            "stats": self.stats.to_dict(),
            "model": None if self.model is None else copy.deepcopy(self.model.state_dict()),
            "optimizer": None
            if self.optimizer is None
            else copy.deepcopy(self.optimizer.state_dict()),
            "rng": torch_get_rng_state(),
        }

    def load_state_dict(self, state: dict[str, Any]) -> "GradAccumShadowCoordinator":
        state = validate_checkpoint_state(state)
        loaded_config = CoordinatorConfig.from_dict(state["config"])
        loaded_config.validate()
        self.config = loaded_config

        self.clock.load_state_dict(state["clock"])
        self.ema.load_state_dict(state["ema"])
        self.buffer.load_state_dict(state["reorder"])
        self.qc.load_state_dict(state.get("qc", {"skipped_seqs": [], "skip_reasons": {}}))
        self.stats.load_dict(state["stats"])

        model_state = state.get("model")
        if self.model is not None and model_state is not None:
            self.model.load_state_dict(model_state)
        optimizer_state = state.get("optimizer")
        if self.optimizer is not None and optimizer_state is not None:
            self.optimizer.load_state_dict(optimizer_state)

        rng_state = state.get("rng")
        if rng_state is not None:
            try:
                import torch

                torch.random.set_rng_state(rng_state)
            except Exception:  # pragma: no cover - RNG restore is best effort
                pass
        return self

    def save_checkpoint(self, path: str | os.PathLike[str]) -> CheckpointReport:
        report = save_state_file(path, self.state_dict())
        report.load_seconds = None
        self._last_report = report
        return report

    def load_checkpoint(
        self,
        path: str | os.PathLike[str],
        *,
        model: nn.Module | None = None,
        optimizer: Any | None = None,
    ) -> tuple[dict[str, Any], CheckpointReport]:
        """Load a snapshot into this coordinator (optionally rebinding objects)."""
        state, load_seconds = load_state_file(path)
        if model is not None:
            self.model = model
        if optimizer is not None:
            self.optimizer = optimizer
        self.load_state_dict(state)
        report = CheckpointReport(
            path=str(Path(path)),
            bytes_written=Path(path).stat().st_size,
            save_seconds=-1.0,
            load_seconds=load_seconds,
        )
        self._last_report = report
        return state, report

    @classmethod
    def resume(
        cls,
        path: str | os.PathLike[str],
        model: nn.Module | None = None,
        optimizer: Any | None = None,
        config: CoordinatorConfig | dict[str, Any] | None = None,
    ) -> "GradAccumShadowCoordinator":
        """Construct a coordinator and restore the full snapshot from ``path``."""
        state, _ = load_state_file(path)
        if config is None:
            config = CoordinatorConfig.from_dict(state["config"])
        coordinator = cls(model=model, optimizer=optimizer, config=config)
        coordinator.load_state_dict(state)
        return coordinator


def torch_get_rng_state() -> Any:
    try:
        import torch

        return torch.random.get_rng_state()
    except Exception:  # pragma: no cover
        return None


# Descriptive aliases matching the mechanism vocabulary of the task.
GradAccumulation = GradAccumShadowCoordinator
GradAccumulationScheduler = GradAccumShadowCoordinator
GradAccumulator = GradAccumShadowCoordinator
GradientAccumulationScheduler = GradAccumShadowCoordinator
ShadowGradAccumCoordinator = GradAccumShadowCoordinator
CoordinatedShadowTrainer = GradAccumShadowCoordinator
