"""Process-local multi-replica communication group.

Real training jobs would back the same small interface (all-reduce sum/max on
prototype-width vectors and scalars) with ``torch.distributed``.  Here a
threaded virtual group provides deterministic, importable CPU behavior while
keeping every replica's sample features strictly local.

Only 0-D / 1-D tensors whose size is bounded by the number of prototypes are
ever exchanged.  The full local similarity matrix is never put on the wire.
"""

from __future__ import annotations

import itertools
import threading
from dataclasses import dataclass, field

import torch


@dataclass
class _Rendezvous:
    slots: dict = field(default_factory=dict)
    barrier: threading.Barrier | None = None


class VirtualComm:
    """Synchronous all-reduce group shared by ``world_size`` worker threads.

    Parameters
    ----------
    world_size:
        Number of replicas participating in the assignment.
    max_payload:
        Optional hard cap on the number of elements exchanged by one
        all-reduce call.  Used by the test-suite to prove that traffic stays
        O(K) regardless of the (possibly highly uneven) local sample counts.
    """

    def __init__(self, world_size: int, max_payload: int | None = None) -> None:
        if not isinstance(world_size, int) or world_size < 1:
            raise ValueError("world_size must be a positive integer")
        self.world_size = world_size
        self.max_payload = max_payload
        self._lock = threading.Lock()
        self._counter = itertools.count()
        self._meetings: dict[int, _Rendezvous] = {}
        self.payload_log: list[int] = []
        self.stage_payloads: dict[str, list[int]] = {}
        self._local = threading.local()

    def mark_stage(self, name: str | None) -> None:
        """Label subsequent collectives (used for traffic audits/tests)."""
        self._local.stage = name

    def _record_payload(self, numel: int) -> None:
        self.payload_log.append(numel)
        stage = getattr(self._local, "stage", None)
        if stage is not None:
            with self._lock:
                self.stage_payloads.setdefault(stage, []).append(numel)

    def _rendezvous(self, tag: int) -> _Rendezvous:
        with self._lock:
            meeting = self._meetings.get(tag)
            if meeting is None:
                meeting = _Rendezvous(
                    barrier=threading.Barrier(self.world_size)
                )
                self._meetings[tag] = meeting
            return meeting

    def next_tag(self) -> int:
        with self._lock:
            return next(self._counter)

    def barrier(self) -> None:
        """Generic group barrier (not tied to a tensor exchange)."""
        tag = self.next_tag()
        meeting = self._rendezvous(tag)
        meeting.barrier.wait()

    def all_reduce_sum(self, tensor: torch.Tensor) -> torch.Tensor:
        """Sum a scalar or prototype-width vector across all replicas.

        Autograd-aware: the backward pass performs the matching all-reduce on
        the upstream gradient, which is exactly what a distributed data
        parallel reducer does and preserves every cross-replica coupling term
        introduced by global normalization.
        """
        if tensor.dim() > 1:
            raise ValueError(
                "all_reduce_sum only exchanges scalars or 1-D marginal "
                f"vectors, got a {tensor.dim()}-D tensor"
            )
        if self.max_payload is not None and tensor.numel() > self.max_payload:
            raise RuntimeError(
                f"payload of {tensor.numel()} elements exceeds the "
                f"O(K) cap of {self.max_payload}"
            )
        self._record_payload(tensor.numel())
        return _AllReduceSum.apply(tensor, self)

    def all_reduce_max(self, tensor: torch.Tensor) -> torch.Tensor:
        """Max of a scalar/vector across replicas; differentiable as identity.

        The maximum is only used to shift logits before exponentiation, which
        leaves the math unchanged.  Its gradient is the piecewise-constant
        argmax selector, but because the shift is a no-op analytically the
        reference treats it as a constant too.
        """
        if tensor.dim() > 1:
            raise ValueError(
                "all_reduce_max only exchanges scalars or 1-D vectors"
            )
        if self.max_payload is not None and tensor.numel() > self.max_payload:
            raise RuntimeError(
                f"payload of {tensor.numel()} elements exceeds the "
                f"O(K) cap of {self.max_payload}"
            )
        self._record_payload(tensor.numel())
        tag = self.next_tag()
        meeting = self._rendezvous(tag)
        with self._lock:
            if tag not in meeting.slots:
                meeting.slots[tag] = []
            meeting.slots[tag].append(tensor.detach().clone())
        meeting.barrier.wait()
        with self._lock:
            stacked = torch.stack(meeting.slots[tag], dim=0)
        return stacked.max(dim=0).values


class _AllReduceSum(torch.autograd.Function):
    @staticmethod
    def forward(ctx, tensor: torch.Tensor, group: VirtualComm):  # type: ignore[override]
        ctx.group = group
        tag = group.next_tag()
        meeting = group._rendezvous(tag)
        with group._lock:
            if tag not in meeting.slots:
                meeting.slots[tag] = []
            meeting.slots[tag].append(tensor.detach().clone())
        meeting.barrier.wait()
        with group._lock:
            reduced = torch.stack(meeting.slots[tag], dim=0).sum(dim=0)
        return reduced

    @staticmethod
    def backward(ctx, grad_output: torch.Tensor):  # type: ignore[override]
        # d/dx_i sum_j x_j = I, and the distributed optimizer expects each
        # rank to receive the *global* gradient, so all-reduce the upstream
        # gradient as well.  This keeps global-normalization coupling alive.
        group: VirtualComm = ctx.group
        tag = group.next_tag()
        meeting = group._rendezvous(tag)
        with group._lock:
            if tag not in meeting.slots:
                meeting.slots[tag] = []
            meeting.slots[tag].append(grad_output.detach().clone())
        meeting.barrier.wait()
        with group._lock:
            grad = torch.stack(meeting.slots[tag], dim=0).sum(dim=0)
        return grad, None
