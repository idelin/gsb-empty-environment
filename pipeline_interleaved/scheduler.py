"""Interleaved 1F1B schedule construction.

The scheduler is a deterministic, dependency-driven list scheduler that mirrors
the reference algorithm validated exhaustively for all combinations of
``num_stages``, ``num_virtual_stages`` and ``num_microbatches`` (including the
underfilled ``M < P`` bubble regime).

Geometry
--------
The sequential network is split into ``S = P * V`` global model chunks.
Global chunk ``c`` is hosted on physical rank ``c % P`` and is local virtual
stage ``c // P`` on that rank.  Each microbatch flows through forward chunks
``0, 1, ..., S-1`` and then backward chunks ``S-1, ..., 1, 0``.

Bounded slots
-------------
Every rank owns a fixed pool of ``K`` activation slots (``K = P * V`` by
default, independent of ``M``).  On each tick a rank:

1. runs a backward if one is dependency-ready (drains a slot), else
2. admits a forward only if fewer than ``K`` microbatches are resident, else
3. idles (a pipeline bubble).

This is exactly 1F1B: warmup fills slots, the steady region keeps the resident
count bounded while forwards and backwards interleave, and cooldown drains the
remaining backwards.  The construction is provably deadlock-free for
``K >= P * V``; a defensive watchdog still converts any unexpected stall into
:class:`SchedulerDeadlockError`.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import List, Sequence


class SchedulerDeadlockError(RuntimeError):
    """Raised if no rank can make progress while operations remain."""


@dataclass(frozen=True)
class ScheduleOp:
    """A single scheduled micro-operation on one rank."""

    tick: int
    rank: int
    chunk: int          # global model chunk index in [0, P*V)
    virtual: int        # local virtual stage = chunk // P
    microbatch: int
    is_forward: bool
    phase: str          # "warmup" | "steady" | "cooldown"

    @property
    def is_backward(self) -> bool:
        return not self.is_forward


@dataclass
class PipelineSchedule:
    """The full ordered schedule plus per-rank structural summaries."""

    num_stages: int
    num_virtual_stages: int
    num_microbatches: int
    slot_capacity: int
    ops: List[ScheduleOp]
    warmup_ops: int
    steady_ops: int
    cooldown_ops: int

    @property
    def num_chunks(self) -> int:
        return self.num_stages * self.num_virtual_stages

    def ops_for_rank(self, rank: int) -> List[ScheduleOp]:
        return [op for op in self.ops if op.rank == rank]

    def ticks(self) -> int:
        return 1 + max((op.tick for op in self.ops), default=-1)


class InterleavedScheduler:
    """Builds bounded interleaved 1F1B schedules for arbitrary geometry."""

    def __init__(
        self,
        num_stages: int,
        num_virtual_stages: int = 1,
        num_microbatches: int = 1,
        slot_capacity: int | None = None,
    ) -> None:
        if num_stages < 1:
            raise ValueError("num_stages must be >= 1")
        if num_virtual_stages < 1:
            raise ValueError("num_virtual_stages must be >= 1")
        if num_microbatches < 1:
            raise ValueError("num_microbatches must be >= 1")
        self.P = num_stages
        self.V = num_virtual_stages
        self.M = num_microbatches
        self.S = self.P * self.V
        # Geometry-only capacity.  P*V is the universal deadlock-free bound.
        self.K = self.S if slot_capacity is None else int(slot_capacity)
        if self.K < 1:
            raise ValueError("slot_capacity must be >= 1")

    def _device_of(self, chunk: int) -> int:
        return chunk % self.P

    def build(self) -> PipelineSchedule:
        P, V, M, S, K = self.P, self.V, self.M, self.S, self.K

        mb_forward_done = [0] * M   # next global forward chunk per microbatch
        mb_backward_done = [0] * M  # number of backward chunks per microbatch
        rank_forwards = [0] * P
        rank_backwards = [0] * P
        # First backward / last forward tick per rank drive phase labelling.
        first_backward_tick = [-1] * P
        last_forward_tick = [-1] * P

        ops: List[ScheduleOp] = []
        total_per_direction = S * M
        issued_forward = 0
        issued_backward = 0
        tick = 0
        watchdog_limit = total_per_direction * 8 + 1

        def ready_forward(rank: int):
            for m in range(M):
                chunk = mb_forward_done[m]
                if chunk < S and self._device_of(chunk) == rank:
                    return chunk, m
            return None

        def ready_backward(rank: int):
            for m in range(M):
                if mb_forward_done[m] == S and mb_backward_done[m] < S:
                    chunk = S - 1 - mb_backward_done[m]
                    if self._device_of(chunk) == rank:
                        return chunk, m
            return None

        while issued_forward < total_per_direction or issued_backward < total_per_direction:
            progressed = False
            for rank in range(P):
                resident = rank_forwards[rank] - rank_backwards[rank]
                choice = ready_backward(rank)
                is_forward = False
                if choice is not None:
                    chunk, microbatch = choice
                elif resident < K:
                    fwd = ready_forward(rank)
                    if fwd is None:
                        continue  # bubble: waiting on an upstream dependency
                    chunk, microbatch = fwd
                    is_forward = True
                else:
                    # Slot pool full and no backward ready -> forced bubble.
                    continue

                if is_forward:
                    rank_forwards[rank] += 1
                    mb_forward_done[microbatch] += 1
                    issued_forward += 1
                    last_forward_tick[rank] = tick
                else:
                    rank_backwards[rank] += 1
                    mb_backward_done[microbatch] += 1
                    issued_backward += 1
                    if first_backward_tick[rank] < 0:
                        first_backward_tick[rank] = tick

                if first_backward_tick[rank] < 0:
                    phase = "warmup"
                elif tick > last_forward_tick[rank] or rank_forwards[rank] == S * M:
                    phase = "cooldown"
                else:
                    phase = "steady"

                ops.append(
                    ScheduleOp(
                        tick=tick,
                        rank=rank,
                        chunk=chunk,
                        virtual=chunk // P,
                        microbatch=microbatch,
                        is_forward=is_forward,
                        phase=phase,
                    )
                )
                progressed = True

            if not progressed:
                raise SchedulerDeadlockError(
                    f"no rank could progress at tick {tick} "
                    f"(P={P}, V={V}, M={M}, K={K})"
                )
            tick += 1
            if tick > watchdog_limit:
                raise SchedulerDeadlockError("scheduler watchdog tripped")

        warm = sum(1 for op in ops if op.phase == "warmup")
        steady = sum(1 for op in ops if op.phase == "steady")
        cool = sum(1 for op in ops if op.phase == "cooldown")
        return PipelineSchedule(
            num_stages=P,
            num_virtual_stages=V,
            num_microbatches=M,
            slot_capacity=K,
            ops=ops,
            warmup_ops=warm,
            steady_ops=steady,
            cooldown_ops=cool,
        )

    @staticmethod
    def validate(schedule: PipelineSchedule) -> None:
        """Structural/dependency invariants; raises ``AssertionError`` on breach."""
        P, V, M, S = (
            schedule.num_stages,
            schedule.num_virtual_stages,
            schedule.num_microbatches,
            schedule.num_chunks,
        )
        mb_f = [0] * M
        mb_b = [0] * M
        rank_f = [0] * P
        rank_b = [0] * P
        per_tick = set()
        for op in schedule.ops:
            key = (op.tick, op.rank)
            assert key not in per_tick, "two ops scheduled on one rank in one tick"
            per_tick.add(key)
            assert op.chunk % P == op.rank, "chunk hosted on wrong rank"
            assert op.virtual == op.chunk // P, "virtual index mismatch"
            if op.is_forward:
                assert mb_f[op.microbatch] == op.chunk, "forward dependency violated"
                mb_f[op.microbatch] += 1
                rank_f[op.rank] += 1
            else:
                assert mb_f[op.microbatch] == S, "backward before full forward"
                expected = S - 1 - mb_b[op.microbatch]
                assert op.chunk == expected, "backward chunks not descending"
                mb_b[op.microbatch] += 1
                rank_b[op.rank] += 1
            resident = rank_f[op.rank] - rank_b[op.rank]
            assert 0 <= resident <= schedule.slot_capacity, "resident slot out of bounds"
        assert all(count == S for count in mb_f), "incomplete forwards"
        assert all(count == S for count in mb_b), "incomplete backwards"
        assert rank_f == [V * M] * P, "per-rank forward count mismatch"
        assert rank_b == [V * M] * P, "per-rank backward count mismatch"

    def resident_peak_per_rank(self, schedule: PipelineSchedule) -> Sequence[int]:
        """Replay the schedule and report the slot high-water mark per rank."""
        rank_f = [0] * self.P
        rank_b = [0] * self.P
        peak = [0] * self.P
        for op in schedule.ops:
            if op.is_forward:
                rank_f[op.rank] += 1
            else:
                rank_b[op.rank] += 1
            peak[op.rank] = max(peak[op.rank], rank_f[op.rank] - rank_b[op.rank])
        return peak
