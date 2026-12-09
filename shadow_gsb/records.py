"""Microbatch records, the bad-batch quality gate and the reorder buffer.

The reassembly layer is deliberately independent of PyTorch tensor maths:
records carry gradient tensors (or tombstones for rejected microbatches), and
:class:`ReorderBuffer` restores canonical ``(window, slot)`` order so that
out-of-order arrivals from multiple shards are aggregated in a deterministic
order identical to a single-copy continuous reference.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Callable, Iterable

import torch

from .errors import ConfigurationError, WindowAssemblyError

#: Gradient mapping: parameter name -> gradient tensor (same shape/dtype as param).
GradientDict = dict[str, torch.Tensor]


@dataclass
class MicroBatch:
    """One microbatch slot in the canonical global stream.

    Attributes:
        seq: Global monotonically increasing microbatch sequence number across
            all shards.  For fixed-size windows the window/slot are derived as
            ``seq // window_size`` and ``seq % window_size``.
        gradients: Per-parameter **mean** gradients produced by
            ``loss.mean().backward()`` (or equivalent).  ``None`` for bad
            batches / tombstones.
        sample_weight: Effective valid sample weight for the microbatch
            (usually the number of samples, possibly multiplied by per-sample
            quality weights).  Used for global window-level normalization.
        shard_id: Provenance shard/route id (used for accounting and debugging;
            normalization is always global across shards).
        window_id: Explicit window id for variable-size windows.  When ``None``
            it is derived from ``seq`` and the coordinator window size.
        slot: Canonical position inside the window (0-based).  When ``None`` it
            is derived from ``seq % window_size`` for fixed windows.
        window_slots: Total number of slots in this window when windows have
            variable size.  Must be consistent for all records of a window.
        valid: ``False`` when the real-time QC rejected the microbatch.
        reason: Optional QC rejection reason.
    """

    seq: int
    gradients: GradientDict | None = None
    sample_weight: float = 1.0
    shard_id: str = "shard-0"
    window_id: int | None = None
    slot: int | None = None
    window_slots: int | None = None
    valid: bool = True
    reason: str | None = None
    metadata: dict[str, Any] = field(default_factory=dict)

    def __post_init__(self) -> None:
        if not isinstance(self.seq, int) or isinstance(self.seq, bool) or self.seq < 0:
            raise ConfigurationError(f"MicroBatch.seq must be a non-negative int, got {self.seq!r}")
        weight = float(self.sample_weight)
        if not math_isfinite(weight) or weight < 0.0:
            raise ConfigurationError(f"sample_weight must be a finite non-negative number, got {self.sample_weight!r}")
        self.sample_weight = weight
        if self.window_id is not None and (not isinstance(self.window_id, int) or self.window_id < 0):
            raise ConfigurationError("window_id must be a non-negative int")
        if self.slot is not None and (not isinstance(self.slot, int) or self.slot < 0):
            raise ConfigurationError("slot must be a non-negative int")
        if self.window_slots is not None and (
            not isinstance(self.window_slots, int) or self.window_slots <= 0
        ):
            raise ConfigurationError("window_slots must be a positive int")
        if not self.valid and self.gradients is not None:
            raise ConfigurationError(
                "A rejected (valid=False) microbatch must not carry gradients"
            )
        if self.valid and self.gradients is None:
            raise ConfigurationError(
                "A valid microbatch must carry gradients; use valid=False for a QC tombstone"
            )

    def canonical_key(self, default_window_size: int) -> tuple[int, int, int]:
        """Return ``(window_id, slot, seq)`` under the fixed-window convention."""
        if self.window_id is None:
            window_id = self.seq // default_window_size
            slot = self.seq % default_window_size
        else:
            window_id = self.window_id
            slot = self.slot if self.slot is not None else self.seq
        return window_id, slot, self.seq

    def to_state(self) -> dict[str, Any]:
        return {
            "seq": self.seq,
            "window_id": self.window_id,
            "slot": self.slot,
            "window_slots": self.window_slots,
            "shard_id": self.shard_id,
            "sample_weight": self.sample_weight,
            "valid": self.valid,
            "reason": self.reason,
            "metadata": dict(self.metadata),
            "gradients": None
            if self.gradients is None
            else {name: tensor.detach().cpu().clone() for name, tensor in self.gradients.items()},
        }

    @classmethod
    def from_state(cls, state: dict[str, Any]) -> "MicroBatch":
        gradients = state.get("gradients")
        if gradients is not None:
            gradients = {name: torch.as_tensor(tensor) for name, tensor in gradients.items()}
        return cls(
            seq=int(state["seq"]),
            gradients=gradients,
            sample_weight=float(state.get("sample_weight", 1.0)),
            shard_id=str(state.get("shard_id", "shard-0")),
            window_id=None if state.get("window_id") is None else int(state["window_id"]),
            slot=None if state.get("slot") is None else int(state["slot"]),
            window_slots=None
            if state.get("window_slots") is None
            else int(state["window_slots"]),
            valid=bool(state.get("valid", True)),
            reason=state.get("reason"),
            metadata=dict(state.get("metadata", {})),
        )


def math_isfinite(value: float) -> bool:
    return value == value and value not in (float("inf"), float("-inf"))


class BadBatchSkip:
    """Real-time quality gate and skip accounting.

    The gate is intentionally side-effect free with respect to training
    counters: rejecting a microbatch only creates a slot tombstone.  The
    coordinator decides whether a window becomes an empty step; neither the
    optimizer clock nor the EMA schedule is advanced by a skip.
    """

    def __init__(self, predicate: Callable[[MicroBatch], bool] | None = None):
        self._predicate = predicate
        self._skipped_seqs: list[int] = []
        self._skip_reasons: dict[int, str] = {}

    @property
    def skipped_count(self) -> int:
        return len(self._skipped_seqs)

    @property
    def skipped_seqs(self) -> tuple[int, ...]:
        return tuple(self._skipped_seqs)

    def is_bad(self, batch: MicroBatch) -> bool:
        if not batch.valid:
            return True
        if self._predicate is None:
            return False
        return bool(self._predicate(batch))

    def inspect(self, batch: MicroBatch) -> MicroBatch:
        """Return a QC-adjudicated copy of ``batch`` (tombstone if bad)."""
        if batch.valid and self.is_bad(batch):
            return self.mark_skipped(batch.seq, batch.window_id, batch.slot,
                                     batch.shard_id, reason="qc_predicate",
                                     window_slots=batch.window_slots)
        return batch

    def mark_skipped(
        self,
        seq: int,
        window_id: int | None = None,
        slot: int | None = None,
        shard_id: str = "shard-0",
        reason: str = "quality_check_failed",
        window_slots: int | None = None,
    ) -> MicroBatch:
        """Record a rejected slot and return its tombstone record."""
        if seq not in self._skip_reasons:
            self._skipped_seqs.append(seq)
        self._skip_reasons[seq] = reason
        return MicroBatch(
            seq=seq,
            gradients=None,
            sample_weight=0.0,
            shard_id=shard_id,
            window_id=window_id,
            slot=slot,
            window_slots=window_slots,
            valid=False,
            reason=reason,
        )

    def state_dict(self) -> dict[str, Any]:
        return {
            "skipped_seqs": list(self._skipped_seqs),
            "skip_reasons": dict(self._skip_reasons),
        }

    def load_state_dict(self, state: dict[str, Any]) -> None:
        self._skipped_seqs = [int(seq) for seq in state.get("skipped_seqs", [])]
        self._skip_reasons = {
            int(seq): str(reason) for seq, reason in state.get("skip_reasons", {}).items()
        }


class _WindowState:
    __slots__ = ("window_id", "expected_slots", "records", "slot_order")

    def __init__(self, window_id: int, expected_slots: int | None):
        self.window_id = window_id
        self.expected_slots = expected_slots
        self.records: dict[int, MicroBatch] = {}
        self.slot_order: list[int] = []


class ReorderBuffer:
    """Reassemble microbatches that arrive out of order across shards.

    Windows are emitted in strict ascending canonical window-id order starting
    at ``start_window_id`` (the drain frontier).  The frontier window is emitted
    only once complete (all addressed slots have a disposition: valid gradient
    or bad tombstone); later windows may already be fully buffered but wait
    behind the frontier.  This guarantees optimizer steps always happen in
    canonical window order -- even under adversarial arrival ordering --
    which is what makes the recovered trajectory match a single-copy continuous
    reference.
    """

    def __init__(self, default_window_size: int = 4, start_window_id: int = 0):
        if default_window_size <= 0:
            raise ConfigurationError("default_window_size must be positive")
        if start_window_id < 0:
            raise ConfigurationError("start_window_id must be >= 0")
        self.default_window_size = int(default_window_size)
        self.start_window_id = int(start_window_id)
        self._windows: dict[int, _WindowState] = {}
        self._seen_seqs: set[int] = set()
        self._frontier: int | None = self.start_window_id
        self.duplicate_count = 0
        self.accepted_count = 0

    @property
    def drain_cursor(self) -> int | None:
        """Canonical frontier: the next window id eligible for emission."""
        return self._frontier

    @property
    def pending_window_count(self) -> int:
        return len(self._windows)

    def pending_record_count(self) -> int:
        return sum(len(window.records) for window in self._windows.values())

    def pending_gradient_bytes(self, element_size: int = 4) -> int:
        total = 0
        for window in self._windows.values():
            for record in window.records.values():
                if record.gradients:
                    for tensor in record.gradients.values():
                        total += tensor.numel() * tensor.element_size()
        return total

    def _resolve_window(self, batch: MicroBatch) -> tuple[int, int, int, int | None]:
        window_id, slot, seq = batch.canonical_key(self.default_window_size)
        expected = batch.window_slots
        if expected is None and batch.window_id is None:
            expected = self.default_window_size
        return window_id, slot, seq, expected

    def add(self, batch: MicroBatch) -> tuple[int, int, bool]:
        """Insert one microbatch.

        Returns ``(window_id, slot, is_duplicate)``.  Duplicate sequence numbers
        are ignored (at-least-once delivery safety).
        """
        window_id, slot, seq, expected = self._resolve_window(batch)
        if seq in self._seen_seqs:
            self.duplicate_count += 1
            return window_id, slot, True
        self._seen_seqs.add(seq)
        self.accepted_count += 1

        window = self._windows.get(window_id)
        if window is None:
            window = _WindowState(window_id, expected)
            self._windows[window_id] = window
        else:
            if expected is not None and window.expected_slots is not None:
                if expected != window.expected_slots:
                    raise WindowAssemblyError(
                        f"Window {window_id} received conflicting slot counts: "
                        f"{window.expected_slots} vs {expected}"
                    )
            elif expected is not None:
                window.expected_slots = expected

        if slot in window.records:
            # Same slot re-delivered under a different seq id: keep first and
            # account as duplicate at slot level.
            self.duplicate_count += 1
            return window_id, slot, True
        window.records[slot] = batch
        window.slot_order.append(slot)
        return window_id, slot, False

    def declare_window(self, window_id: int, expected_slots: int) -> None:
        """Pre-register a variable-size window boundary."""
        if expected_slots <= 0:
            raise ConfigurationError("expected_slots must be positive")
        window = self._windows.get(window_id)
        if window is None:
            window = _WindowState(window_id, expected_slots)
            self._windows[window_id] = window
        elif window.expected_slots is None:
            window.expected_slots = expected_slots
        elif window.expected_slots != expected_slots:
            raise WindowAssemblyError(
                f"Window {window_id} declared with {expected_slots} slots but already "
                f"expected {window.expected_slots}"
            )

    def is_complete(self, window_id: int) -> bool:
        window = self._windows.get(window_id)
        if window is None or window.expected_slots is None:
            return False
        return len(window.records) >= window.expected_slots and all(
            slot in window.records for slot in range(window.expected_slots)
        )

    def _ordered_records(self, window: _WindowState) -> list[MicroBatch]:
        return [window.records[slot] for slot in sorted(window.records)]

    def drain_ready(self) -> list[list[MicroBatch]]:
        """Drain complete windows at the canonical frontier, in id order."""
        drained: list[list[MicroBatch]] = []
        while self._frontier is not None:
            frontier = self._frontier
            if frontier not in self._windows or not self.is_complete(frontier):
                break
            window = self._windows.pop(frontier)
            drained.append(self._ordered_records(window))
            self._frontier = frontier + 1
        return drained

    def flush(self, *, include_partial: bool = True) -> list[list[MicroBatch]]:
        """Drain remaining windows at end-of-stream.

        Complete windows are emitted in id order.  A partial cursor window is
        emitted with the slots that arrived (missing slots are treated as
        absent); callers normally pair this with an end-of-epoch boundary.
        """
        drained = self.drain_ready()
        if not include_partial:
            return drained
        while self._windows:
            window_id = min(self._windows)
            window = self._windows.pop(window_id)
            drained.append(self._ordered_records(window))
        self._frontier = None
        return drained

    def state_dict(self) -> dict[str, Any]:
        return {
            "default_window_size": self.default_window_size,
            "start_window_id": self.start_window_id,
            "drain_cursor": self._frontier,
            "seen_seqs": sorted(self._seen_seqs),
            "duplicate_count": self.duplicate_count,
            "accepted_count": self.accepted_count,
            "windows": {
                str(window_id): {
                    "expected_slots": window.expected_slots,
                    "records": [
                        window.records[slot].to_state()
                        for slot in sorted(window.records)
                    ],
                }
                for window_id, window in sorted(self._windows.items())
            },
        }

    def load_state_dict(self, state: dict[str, Any]) -> None:
        if not isinstance(state, dict) or "windows" not in state:
            raise WindowAssemblyError("Invalid ReorderBuffer state")
        self.default_window_size = int(state.get("default_window_size", self.default_window_size))
        self.start_window_id = int(state.get("start_window_id", self.start_window_id))
        self._windows = {}
        self._seen_seqs = set()
        self.duplicate_count = int(state.get("duplicate_count", 0))
        self.accepted_count = int(state.get("accepted_count", 0))
        for seq in state.get("seen_seqs", []):
            self._seen_seqs.add(int(seq))
        for key, window_state in state["windows"].items():
            window_id = int(key)
            expected = window_state.get("expected_slots")
            window = _WindowState(window_id, None if expected is None else int(expected))
            for record_state in window_state.get("records", []):
                record = MicroBatch.from_state(record_state)
                _, slot, seq = record.canonical_key(self.default_window_size)
                window.records[slot] = record
                window.slot_order.append(slot)
                self._seen_seqs.add(seq)
            self._windows[window_id] = window
        cursor = state.get("drain_cursor")
        self._frontier = None if cursor is None else int(cursor)

    def __len__(self) -> int:
        return self.pending_record_count()


def iter_windows(records: Iterable[MicroBatch], window_size: int) -> list[list[MicroBatch]]:
    """Convenience: group an ordered iterable of records into fixed windows."""
    grouped: dict[int, list[MicroBatch]] = {}
    for batch in records:
        window_id, _, _ = batch.canonical_key(window_size)
        grouped.setdefault(window_id, []).append(batch)
    return [
        sorted(grouped[wid], key=lambda batch: batch.seq)
        for wid in sorted(grouped)
    ]
