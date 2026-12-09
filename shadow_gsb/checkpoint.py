"""Full-state checkpoint serialization and recovery helpers.

Checkpoints are versioned, plain-data + tensor mappings written with
``torch.save`` into an atomic temp-file-and-rename sequence so an interrupted
write cannot leave a corrupt snapshot.  The mapping contains everything needed
to resume bit-for-bit: coordinator config, optimizer clock, decay schedule
config, shadow EMA tensors, the reorder buffer (including in-flight windows),
QC skip accounting, model parameters and optimizer state.
"""

from __future__ import annotations

import os
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import torch

from .errors import CheckpointFormatError

CHECKPOINT_FORMAT = "shadow_gsb.checkpoint"
CHECKPOINT_VERSION = 1

#: Conservative budgets used by the acceptance/budget tests.  They are generous
#: for CPU models up to ~1M parameters and shared CI machines; the implementation
#: itself adds only one shadow model copy plus bounded in-flight contributions.
DEFAULT_SAVE_TIME_BUDGET_SECONDS = 10.0
DEFAULT_LOAD_TIME_BUDGET_SECONDS = 10.0
#: Checkpoint bytes <= SIZE_RATIO * live parameter bytes + fixed overhead.
DEFAULT_SIZE_RATIO = 24.0
DEFAULT_SIZE_OVERHEAD_BYTES = 4 * 1024 * 1024


@dataclass
class CheckpointReport:
    path: str
    bytes_written: int
    save_seconds: float
    load_seconds: float | None = None

    @property
    def mib(self) -> float:
        return self.bytes_written / (1024.0 * 1024.0)


def tensor_storage_bytes(state: Any) -> int:
    """Recursively sum ``numel * element_size`` for all tensors in a state."""
    total = 0
    if isinstance(state, torch.Tensor):
        return state.numel() * state.element_size()
    if isinstance(state, dict):
        for value in state.values():
            total += tensor_storage_bytes(value)
    elif isinstance(state, (list, tuple, set)):
        for value in state:
            total += tensor_storage_bytes(value)
    return total


def validate_checkpoint_state(state: Any) -> dict[str, Any]:
    if not isinstance(state, dict):
        raise CheckpointFormatError("Checkpoint payload must be a mapping")
    if state.get("format") != CHECKPOINT_FORMAT:
        raise CheckpointFormatError(
            f"Unrecognized checkpoint format {state.get('format')!r}; "
            f"expected {CHECKPOINT_FORMAT!r}"
        )
    version = state.get("version")
    if version != CHECKPOINT_VERSION:
        raise CheckpointFormatError(
            f"Unsupported checkpoint version {version!r}; supported: {CHECKPOINT_VERSION}"
        )
    for key in ("config", "clock", "ema", "reorder", "stats"):
        if key not in state:
            raise CheckpointFormatError(f"Checkpoint is missing required section {key!r}")
    return state


def save_state_file(path: str | os.PathLike[str], state: dict[str, Any]) -> CheckpointReport:
    """Atomically write ``state`` to ``path`` and return a timing/size report."""
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = target.with_name(f".{target.name}.tmp-{os.getpid()}")
    started = time.perf_counter()
    try:
        torch.save(state, str(tmp_path))
        os.replace(tmp_path, target)
    except BaseException:
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass
        raise
    save_seconds = time.perf_counter() - started
    bytes_written = target.stat().st_size
    return CheckpointReport(
        path=str(target),
        bytes_written=bytes_written,
        save_seconds=save_seconds,
    )


def load_state_file(path: str | os.PathLike[str]) -> tuple[dict[str, Any], float]:
    """Load and validate a checkpoint; returns ``(state, load_seconds)``."""
    target = Path(path)
    started = time.perf_counter()
    try:
        state = torch.load(str(target), map_location="cpu")
    except Exception as exc:  # pragma: no cover - depends on torch internals
        raise CheckpointFormatError(f"Failed to read checkpoint {target}: {exc}") from exc
    load_seconds = time.perf_counter() - started
    validate_checkpoint_state(state)
    return state, load_seconds


def check_budget(
    report: CheckpointReport,
    parameter_bytes: int,
    *,
    save_budget_seconds: float = DEFAULT_SAVE_TIME_BUDGET_SECONDS,
    load_budget_seconds: float = DEFAULT_LOAD_TIME_BUDGET_SECONDS,
    size_ratio: float = DEFAULT_SIZE_RATIO,
    size_overhead_bytes: int = DEFAULT_SIZE_OVERHEAD_BYTES,
) -> list[str]:
    """Return a list of budget violations (empty list means all budgets pass)."""
    violations: list[str] = []
    if report.save_seconds > save_budget_seconds:
        violations.append(
            f"save time {report.save_seconds:.3f}s exceeds budget {save_budget_seconds:.3f}s"
        )
    if report.load_seconds is not None and report.load_seconds > load_budget_seconds:
        violations.append(
            f"load time {report.load_seconds:.3f}s exceeds budget {load_budget_seconds:.3f}s"
        )
    size_limit = int(size_ratio * max(parameter_bytes, 1)) + size_overhead_bytes
    if report.bytes_written > size_limit:
        violations.append(
            f"checkpoint size {report.bytes_written} bytes exceeds budget {size_limit} bytes "
            f"(parameter bytes={parameter_bytes}, ratio={size_ratio})"
        )
    return violations
