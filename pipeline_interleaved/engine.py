"""Execution engine coupling the scheduler to CPU PyTorch autograd.

The engine is functional and synchronous (a faithful CPU model of distributed
pipeline ranks).  It walks the precomputed :class:`PipelineSchedule` and, for
each micro-operation:

* **forward** -- acquires an activation :class:`ActivationSlot`, snapshots the
  installed :class:`WeightVersionRegistry` versions, runs the chunk under
  ``torch.no_grad`` boundaries so each chunk is an independent autograd graph,
  and stores the boundary input in the slot.
* **backward** -- re-checks the weight version, calls ``torch.autograd.backward``
  on the chunk's saved graph with the incoming gradient, accumulates into
  ``parameter.grad``, and releases the slot.

Boundary tensors are detached between chunks, exactly as cross-device
activation tensors would be in a real distributed run; gradients across chunk
boundaries are propagated manually.  This yields the same per-parameter
gradients and the same global (mean-reduced) loss as a single sequential
network, up to floating-point round-off.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Dict, List, Optional, Sequence

import torch
import torch.nn as nn

from .chunks import ModelChunk
from .scheduler import InterleavedScheduler, PipelineSchedule, ScheduleOp
from .slots import ActivationSlot, ActivationSlotPool
from .weights import WeightVersionRegistry


@dataclass
class _InFlight:
    """Per-microbatch bookkeeping held inside an activation slot."""

    slot: ActivationSlot
    chunk: int
    input_requires_grad: bool
    saved_input: Optional[torch.Tensor]
    output: torch.Tensor
    weight_snapshot: Dict[nn.Parameter, int]
    incoming_grad: Optional[torch.Tensor] = None


@dataclass
class PipelineResult:
    """Outcome of one pipeline iteration."""

    loss: torch.Tensor
    microbatch_losses: List[torch.Tensor]
    peak_slots_per_rank: List[int]
    slot_capacity_per_rank: List[int]
    schedule: PipelineSchedule
    ticks: int
    gradient_norms: Dict[str, float] = field(default_factory=dict)


class PipelineEngine:
    """Runs an interleaved 1F1B iteration over CPU model chunks.

    Args:
        chunks: Globally ordered model chunks (see ``build_interleaved_chunks``).
        num_stages: Physical ranks ``P``.
        num_virtual_stages: Virtual chunks per rank ``V``.
        loss_fn: ``loss(output, target)`` scalar loss applied per microbatch.
        slot_capacity: Optional override for the per-rank activation pool size.
            Defaults to the geometry-only bound ``P * V``.
    """

    def __init__(
        self,
        chunks: Sequence[ModelChunk],
        num_stages: int,
        num_virtual_stages: int,
        loss_fn,
        slot_capacity: Optional[int] = None,
    ) -> None:
        self.chunks = list(chunks)
        self.P = num_stages
        self.V = num_virtual_stages
        self.S = self.P * self.V
        if len(self.chunks) != self.S:
            raise ValueError(f"expected {self.S} chunks, got {len(self.chunks)}")
        self.loss_fn = loss_fn
        capacity = self.S if slot_capacity is None else slot_capacity
        self.pools: List[ActivationSlotPool] = [
            ActivationSlotPool(rank=rank, capacity=capacity) for rank in range(self.P)
        ]
        self.versions = WeightVersionRegistry()
        for chunk in self.chunks:
            self.versions.register_module(chunk.module, prefix=f"chunk{chunk.chunk_id}")
        # microbatch -> list of _InFlight, indexed by global chunk id
        self._inflight: List[Dict[int, _InFlight]] = []
        self._microbatch_inputs: List[torch.Tensor] = []
        self._microbatch_targets: List[torch.Tensor] = []
        self.zero_grad()

    def zero_grad(self) -> None:
        for chunk in self.chunks:
            for param in chunk.module.parameters():
                param.grad = None
        for pool in self.pools:
            pool.reset()

    def parameters(self) -> List[nn.Parameter]:
        params: List[nn.Parameter] = []
        for chunk in self.chunks:
            params.extend(chunk.module.parameters())
        return params

    def _chunk_by_id(self, chunk_id: int) -> ModelChunk:
        return self.chunks[chunk_id]

    def run_step(
        self,
        microbatch_inputs: Sequence[torch.Tensor],
        microbatch_targets: Sequence[torch.Tensor],
    ) -> PipelineResult:
        """Execute one full optimizer-step-worth of microbatches.

        Gradients accumulate across microbatches in ``parameter.grad``.  No
        optimizer step is taken; call :meth:`commit_weights` only after this
        method returns, which is the single legal weight-version bump point.
        """
        if len(microbatch_inputs) != len(microbatch_targets):
            raise ValueError("inputs and targets must have equal length")
        if not microbatch_inputs:
            raise ValueError("at least one microbatch is required")
        self.zero_grad()
        M = len(microbatch_inputs)
        self._microbatch_inputs = list(microbatch_inputs)
        self._microbatch_targets = list(microbatch_targets)
        self._inflight = [dict() for _ in range(M)]

        scheduler = InterleavedScheduler(self.P, self.V, M, self.pools[0].capacity)
        schedule = scheduler.build()
        InterleavedScheduler.validate(schedule)

        microbatch_losses: List[Optional[torch.Tensor]] = [None] * M

        for op in schedule.ops:
            if op.is_forward:
                self._run_forward(op)
            else:
                self._run_backward(op, microbatch_losses)

        if any(loss is None for loss in microbatch_losses):
            raise RuntimeError("not every microbatch produced a loss (missing tail backward)")

        total_loss = torch.stack([loss.detach() for loss in microbatch_losses]).mean()
        peak = [pool.peak_used for pool in self.pools]
        capacities = [pool.capacity for pool in self.pools]
        grad_norms = {
            name: float(param.grad.detach().norm())
            for chunk in self.chunks
            for name, param in chunk.module.named_parameters()
            if param.grad is not None
        }
        return PipelineResult(
            loss=total_loss,
            microbatch_losses=[loss.detach() for loss in microbatch_losses],
            peak_slots_per_rank=peak,
            slot_capacity_per_rank=capacities,
            schedule=schedule,
            ticks=schedule.ticks(),
            gradient_norms=grad_norms,
        )

    def _run_forward(self, op: ScheduleOp) -> None:
        m = op.microbatch
        pool = self.pools[op.rank]
        slot = pool.acquire(m)
        chunk = self._chunk_by_id(op.chunk)

        if op.chunk == 0:
            boundary_in = self._microbatch_inputs[m]
        else:
            upstream = self._inflight[m][op.chunk - 1]
            boundary_in = upstream.output
        # Detach at the chunk edge: this is the cross-rank activation tensor.
        x = boundary_in.detach()
        requires_grad = any(p.requires_grad for p in chunk.module.parameters())
        x.requires_grad_(requires_grad)
        # We read ``x.grad`` from the adjacent chunk's backward, so retain it
        # explicitly even though x is a non-leaf detached boundary tensor.
        if requires_grad:
            x.retain_grad()

        snapshot = self.versions.snapshot(list(chunk.module.parameters()))
        out = chunk.module(x)

        self._inflight[m][op.chunk] = _InFlight(
            slot=slot,
            chunk=op.chunk,
            input_requires_grad=requires_grad,
            saved_input=x,
            output=out,
            weight_snapshot=snapshot,
        )

    def _run_backward(self, op: ScheduleOp, microbatch_losses) -> None:
        m = op.microbatch
        record = self._inflight[m].get(op.chunk)
        if record is None:
            raise RuntimeError(
                f"backward for chunk {op.chunk}, microbatch {m} has no live activation slot"
            )
        chunk = self._chunk_by_id(op.chunk)
        self.versions.assert_matches(record.weight_snapshot)

        params = [p for p in chunk.module.parameters() if p.requires_grad]
        inputs = [record.saved_input] if record.input_requires_grad else []
        if op.chunk == self.S - 1:
            # Seed autograd from the scalar per-microbatch loss.
            target = self._microbatch_targets[m]
            loss = self.loss_fn(record.output, target)
            microbatch_losses[m] = loss
            torch.autograd.backward(loss, grad_tensors=None, inputs=params + inputs)
            grad_of_output = record.saved_input.grad if record.input_requires_grad else None
        else:
            # The downstream chunk (c+1) already back-propagated into its own
            # input, which is this chunk's detached output.  Use that captured
            # boundary gradient as the upstream vector for this chunk's backward.
            grad_out = record.incoming_grad
            if grad_out is None:
                raise RuntimeError(
                    f"missing incoming gradient at chunk {op.chunk}, microbatch {m}"
                )
            torch.autograd.backward(
                record.output, grad_tensors=grad_out, inputs=params + inputs
            )
            grad_of_output = record.saved_input.grad if record.input_requires_grad else None

        # Hand the freshly computed boundary gradient to the upstream producer
        # (chunk c-1) before this record is destroyed and its slot recycled.
        if op.chunk > 0 and grad_of_output is not None:
            producer = self._inflight[m][op.chunk - 1]
            producer.incoming_grad = grad_of_output

        # Free autograd graph state and the activation slot deterministically.
        self._inflight[m].pop(op.chunk)
        self.pools[op.rank].release(record.slot, m)

    def commit_weights(self) -> int:
        """Mark a legal weight commit after all microbatch backwards complete."""
        for pool in self.pools:
            if pool.in_use != 0:
                raise RuntimeError("cannot commit weights while activation slots are resident")
        return self.versions.bump_all()
