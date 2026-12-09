"""Optimizer step clock and adaptive decay-warmup schedule.

The :class:`OptimizerStepClock` is the *single source of truth* for the number
of completed **effective** optimizer steps.  Bad microbatches and windows that
contain no valid microbatch ("empty steps") never advance it.

:class:`DecayWarmup` is a stateless monotonic curve indexed by the clock value.
Because the curve is a pure function of the clock, persisting the clock and the
schedule configuration is enough to reproduce the exact warmup trajectory after
a restart -- the decay curve can never drift out of alignment with the optimizer
step counter.
"""

from __future__ import annotations

import math
from dataclasses import asdict, dataclass
from typing import Any, Literal

from .errors import ConfigurationError

DecayMode = Literal["linear", "exponential", "rational", "classic", "constant"]

_DECAY_MODES = ("linear", "exponential", "rational", "classic", "constant")


@dataclass(frozen=True)
class DecayWarmupConfig:
    """Configuration for the EMA decay warmup curve.

    ``step`` passed to :meth:`DecayWarmup.decay_at` is the 1-based count of
    completed effective optimizer steps (i.e. ``OptimizerStepClock.step``
    *after* the step has been advanced).
    """

    decay_max: float = 0.9999
    decay_start: float = 0.0
    warmup_steps: int = 1000
    mode: DecayMode = "linear"
    classic_denominator_offset: int = 0

    def validate(self) -> None:
        if not (0.0 <= self.decay_max <= 1.0):
            raise ConfigurationError(f"decay_max must be in [0, 1], got {self.decay_max}")
        if not (0.0 <= self.decay_start <= 1.0):
            raise ConfigurationError(f"decay_start must be in [0, 1], got {self.decay_start}")
        if self.decay_start > self.decay_max:
            raise ConfigurationError(
                f"decay_start ({self.decay_start}) must be <= decay_max ({self.decay_max})"
            )
        if self.warmup_steps < 0:
            raise ConfigurationError(f"warmup_steps must be >= 0, got {self.warmup_steps}")
        if self.mode not in _DECAY_MODES:
            raise ConfigurationError(
                f"Unknown decay mode {self.mode!r}; expected one of {_DECAY_MODES}"
            )
        if self.classic_denominator_offset < 0:
            raise ConfigurationError("classic_denominator_offset must be >= 0")

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)

    @classmethod
    def from_dict(cls, data: dict[str, Any]) -> "DecayWarmupConfig":
        if not isinstance(data, dict):
            raise ConfigurationError("DecayWarmupConfig state must be a mapping")
        known = {f for f in cls.__dataclass_fields__}  # type: ignore[attr-defined]
        return cls(**{k: v for k, v in data.items() if k in known})


class DecayWarmup:
    """Monotonic EMA decay schedule driven by :class:`OptimizerStepClock`.

    The schedule keeps no mutable counter of its own.  All state is the
    (immutable) configuration; the decay at any step is computed on demand.
    """

    def __init__(self, config: DecayWarmupConfig | dict[str, Any] | None = None, **kwargs: Any):
        if config is None:
            config = DecayWarmupConfig(**kwargs)
        elif isinstance(config, dict):
            config = DecayWarmupConfig.from_dict(config)
        elif kwargs:
            raise ConfigurationError("Pass either a DecayWarmupConfig or keyword arguments")
        self._config = config
        self._config.validate()

    @property
    def config(self) -> DecayWarmupConfig:
        return self._config

    def decay_at(self, step: int) -> float:
        """Return the decay rate for the given 1-based optimizer step."""
        if not isinstance(step, (int,)) or isinstance(step, bool):
            raise ConfigurationError(f"step must be an int, got {type(step).__name__}")
        if step < 0:
            raise ConfigurationError(f"step must be >= 0, got {step}")
        cfg = self._config
        if cfg.mode == "constant" or cfg.decay_max == cfg.decay_start:
            return float(cfg.decay_max)

        s = float(step)
        width = float(max(cfg.warmup_steps, 1))
        span = cfg.decay_max - cfg.decay_start

        if cfg.mode == "linear":
            fraction = min(1.0, s / width) if cfg.warmup_steps > 0 else 1.0
            decay = cfg.decay_start + span * fraction
        elif cfg.mode == "exponential":
            fraction = 1.0 - math.exp(-s / width)
            decay = cfg.decay_start + span * fraction
        elif cfg.mode == "rational":
            denominator = cfg.warmup_steps + step
            fraction = step / denominator if denominator > 0 else 1.0
            decay = cfg.decay_start + span * fraction
        elif cfg.mode == "classic":
            # Literature-style EMA warmup: low decay early (shadow tracks the
            # live model aggressively), converging towards decay_max.
            denominator = cfg.warmup_steps + cfg.classic_denominator_offset + step
            decay = (step + 1.0) / denominator if denominator > 0 else cfg.decay_max
            decay = min(cfg.decay_max, decay)
            decay = max(cfg.decay_start, decay)
        else:  # pragma: no cover - validated in config
            raise ConfigurationError(f"Unknown decay mode {cfg.mode!r}")

        # Floating point safety: never leave the configured range and never
        # produce a decay outside [0, 1].
        return float(min(1.0, max(0.0, decay)))

    def __call__(self, step: int) -> float:
        return self.decay_at(step)

    def values(self, steps: int) -> list[float]:
        """Decay values for steps ``1..steps`` (convenience for checks)."""
        return [self.decay_at(step) for step in range(1, steps + 1)]

    def state_dict(self) -> dict[str, Any]:
        return {"config": self._config.to_dict()}

    @classmethod
    def from_state_dict(cls, state: dict[str, Any]) -> "DecayWarmup":
        return cls(DecayWarmupConfig.from_dict(state["config"]))


class OptimizerStepClock:
    """Counts effective optimizer steps and (separately) empty windows.

    ``step`` is advanced exactly once per completed effective accumulation
    window.  ``empty_windows`` counts all-bad / zero-weight windows that never
    produced an optimizer update; it is informational and must never be fed
    into the decay schedule.
    """

    def __init__(self, initial_step: int = 0, initial_empty_windows: int = 0):
        if initial_step < 0:
            raise ConfigurationError("initial_step must be >= 0")
        if initial_empty_windows < 0:
            raise ConfigurationError("initial_empty_windows must be >= 0")
        self._step = int(initial_step)
        self._empty_windows = int(initial_empty_windows)

    @property
    def step(self) -> int:
        return self._step

    @property
    def empty_windows(self) -> int:
        return self._empty_windows

    def advance(self, count: int = 1) -> int:
        """Advance the optimizer step counter by ``count`` effective steps."""
        if not isinstance(count, int) or isinstance(count, bool) or count <= 0:
            raise ConfigurationError(f"advance count must be a positive int, got {count!r}")
        self._step += count
        return self._step

    def note_empty_window(self) -> int:
        """Record an empty window without touching the optimizer step count."""
        self._empty_windows += 1
        return self._empty_windows

    def reset(self) -> None:
        self._step = 0
        self._empty_windows = 0

    def state_dict(self) -> dict[str, int]:
        return {"step": self._step, "empty_windows": self._empty_windows}

    def load_state_dict(self, state: dict[str, Any]) -> None:
        if not isinstance(state, dict) or "step" not in state:
            raise ConfigurationError("Invalid OptimizerStepClock state")
        step = int(state["step"])
        empty = int(state.get("empty_windows", 0))
        if step < 0 or empty < 0:
            raise ConfigurationError("Clock state contains negative counters")
        self._step = step
        self._empty_windows = empty
