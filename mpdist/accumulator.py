"""Gradient-only distributed accumulation used by custom training loops."""

from __future__ import annotations

from collections.abc import Sequence
from typing import Optional

import torch
import torch.distributed as dist

from ._dist import reduce_overflow, reduce_overflow_and_count, world_size


class DistributedGradientAccumulator:
    """Accumulate micro-batch gradients in FP32 and reduce them once.

    ``templates`` only fixes shapes/dtypes; their values are not used. The
    accumulator is useful when a training loop already computes gradients and
    only needs the exact same averaging/skip semantics as the model-level
    stepper.
    """

    def __init__(
        self,
        templates: Sequence[torch.Tensor] | torch.Tensor,
        process_group: Optional[dist.ProcessGroup] = None,
        normalize: bool = True,
    ) -> None:
        if isinstance(templates, torch.Tensor):
            templates = [templates]
        if not templates:
            raise ValueError("templates must not be empty")
        self.process_group = process_group
        self.normalize = bool(normalize)
        self._sums: list[torch.Tensor] = [
            torch.zeros(
                tuple(template.shape),
                dtype=torch.float32,
                device="cpu",
            )
            for template in templates
        ]
        self._found_inf = False
        self._local_count = 0
        self._world_size = world_size(process_group)
        self._gradient_scale = 1.0

    @property
    def gradients(self) -> list[torch.Tensor]:
        return self._sums

    @property
    def found_inf(self) -> bool:
        return self._found_inf

    @property
    def local_count(self) -> int:
        return self._local_count

    def accumulate(
        self,
        gradients: Sequence[torch.Tensor] | torch.Tensor,
        loss_scale: float = 1.0,
        overflow: Optional[bool] = None,
        count: int = 1,
    ) -> None:
        if isinstance(gradients, torch.Tensor):
            gradients = [gradients]
        if len(gradients) != len(self._sums):
            raise ValueError("gradient count does not match templates")
        if overflow:
            self._found_inf = True
        loss_scale = float(loss_scale)
        if loss_scale <= 0.0:
            raise ValueError("loss_scale must be positive")
        if self._local_count == 0:
            self._gradient_scale = loss_scale
        elif loss_scale != self._gradient_scale:
            raise ValueError(
                "cannot mix differently scaled gradients in one accumulation cycle"
            )
        if not self._found_inf:
            for target, grad in zip(self._sums, gradients):
                if grad.is_sparse:
                    grad = grad.to_dense()
                value = grad.detach().to(device="cpu", dtype=torch.float32)
                target.add_(value)
        self._local_count += max(1, int(count))

    def synchronize(self) -> tuple[bool, list[torch.Tensor]]:
        overflow, total_count = reduce_overflow_and_count(
            self._found_inf, self._local_count, group=self.process_group
        )
        if overflow:
            self.reset()
            return True, []

        if self._world_size > 1:
            for sum_ in self._sums:
                dist.all_reduce(sum_, op=dist.ReduceOp.SUM, group=self.process_group)

        reduced_inf = any(
            not bool(torch.isfinite(sum_).all().item()) for sum_ in self._sums
        )
        overflow = reduce_overflow(reduced_inf, group=self.process_group)
        if overflow:
            self.reset()
            return True, []

        result = self._sums
        divisor = float(self._gradient_scale)
        if self.normalize and total_count > 0:
            divisor *= float(total_count)
        if divisor != 1.0:
            for sum_ in result:
                sum_.div_(divisor)
        self._sums = [torch.zeros_like(sum_) for sum_ in result]
        self._found_inf = False
        self._local_count = 0
        self._gradient_scale = 1.0
        return False, result

    def finalize(self) -> Optional[list[torch.Tensor]]:
        overflow, gradients = self.synchronize()
        return None if overflow else gradients

    def reset(self) -> None:
        for sum_ in self._sums:
            sum_.zero_()
        self._found_inf = False
        self._local_count = 0
        self._gradient_scale = 1.0


MixedPrecisionGradientAccumulator = DistributedGradientAccumulator


__all__ = [
    "DistributedGradientAccumulator",
    "MixedPrecisionGradientAccumulator",
]
