"""Fixed-capacity activation slot management.

A pipeline rank must remember, for every in-flight microbatch, the saved
activations and autograd state required by its eventual backward pass.  In a
naive implementation one dictionary keyed by ``microbatch_id`` is kept for the
whole iteration, so the number of resident entries grows linearly with the
total number of microbatches ``M``.

:class:`ActivationSlotPool` instead pre-allocates a small, fixed number of
integer slot indices determined solely by the pipeline geometry.  A forward
acquires a slot; the matching backward releases it.  Because the scheduler
never admits a forward when no slot is free, the resident count is bounded by
``capacity`` regardless of ``M``.

The pool is intentionally strict: double release, release of an unowned slot,
and acquisition from an exhausted pool all raise, which turns an index
aliasing bug into an immediate, locatable error rather than a silent gradient
overwrite at the tail of the iteration.
"""

from __future__ import annotations

from collections import deque
from dataclasses import dataclass, field
from typing import Deque, Dict, Optional


class SlotExhaustedError(RuntimeError):
    """Raised when a forward is admitted without any free activation slot."""


class SlotOwnershipError(RuntimeError):
    """Raised on a slot acquire/release bookkeeping violation."""


@dataclass(frozen=True)
class ActivationSlot:
    """A handle to one fixed activation-slot index on a particular rank."""

    rank: int
    index: int

    def __repr__(self) -> str:  # pragma: no cover - cosmetic
        return f"ActivationSlot(rank={self.rank}, index={self.index})"


@dataclass
class ActivationSlotPool:
    """A bounded pool of activation slots for a single pipeline rank.

    Args:
        rank: Physical stage (rank) that owns this pool.
        capacity: Maximum number of concurrently resident microbatches.  Must
            be geometry-only (e.g. ``num_stages * num_virtual_stages``), never
            derived from the microbatch count.
    """

    rank: int
    capacity: int
    _free: Deque[int] = field(init=False)
    _owner: Dict[int, int] = field(init=False)
    _peak_used: int = field(default=0, init=False)

    def __post_init__(self) -> None:
        if self.capacity <= 0:
            raise ValueError("activation slot capacity must be positive")
        self._free = deque(range(self.capacity))
        self._owner = {}

    @property
    def in_use(self) -> int:
        """Number of slots currently held by in-flight microbatches."""
        return len(self._owner)

    @property
    def peak_used(self) -> int:
        """High-water mark of concurrently held slots since creation/reset."""
        return self._peak_used

    @property
    def has_free_slot(self) -> bool:
        return bool(self._free)

    def acquire(self, microbatch_id: int) -> ActivationSlot:
        """Reserve a free slot and bind it to ``microbatch_id``.

        Raises:
            SlotExhaustedError: if every slot is currently resident.
            SlotOwnershipError: if the same microbatch already holds a slot
                (a forward was scheduled twice for one in-flight microbatch).
        """
        if microbatch_id in self._owner.values():
            raise SlotOwnershipError(
                f"rank {self.rank}: microbatch {microbatch_id} already holds a slot"
            )
        if not self._free:
            raise SlotExhaustedError(
                f"rank {self.rank}: activation pool of capacity {self.capacity} "
                f"is exhausted; refusing to grow with microbatch count"
            )
        index = self._free.popleft()
        self._owner[index] = microbatch_id
        self._peak_used = max(self._peak_used, len(self._owner))
        return ActivationSlot(rank=self.rank, index=index)

    def release(self, slot: ActivationSlot, microbatch_id: int) -> None:
        """Return ``slot`` after the matching backward has consumed it."""
        if slot.rank != self.rank:
            raise SlotOwnershipError(
                f"rank {self.rank}: slot belongs to rank {slot.rank}"
            )
        owner = self._owner.get(slot.index)
        if owner is None:
            raise SlotOwnershipError(
                f"rank {self.rank}: slot {slot.index} released twice or never acquired"
            )
        if owner != microbatch_id:
            raise SlotOwnershipError(
                f"rank {self.rank}: slot {slot.index} owned by microbatch {owner} "
                f"but released as microbatch {microbatch_id} (index mismatch)"
            )
        del self._owner[slot.index]
        self._free.append(slot.index)

    def owner_of(self, slot_index: int) -> Optional[int]:
        return self._owner.get(slot_index)

    def reset(self) -> None:
        """Return all slots to the free state for a fresh iteration."""
        self._free = deque(range(self.capacity))
        self._owner = {}
        self._peak_used = 0
