"""Two-pass microbatch accumulation with full-batch BatchNorm semantics."""

from __future__ import annotations

from typing import Any, Callable, List, Optional, Sequence

from torch import Tensor

from .core import (
    MaskedBatchNormResult,
    masked_batch_norm,
)


class MaskedNormAccumulator:
    """Accumulate local microbatches before producing normalized outputs.

    Normalizing each microbatch with its own statistics is not equivalent to
    normalizing the concatenated batch.  This object therefore stores the
    local microbatches, forms one set of global statistics at :meth:`finalize`,
    and only then creates the normalized outputs.  Backward through those
    outputs includes the complete derivative through the global mean and
    variance.

    Each call to :meth:`add_step` represents one local microbatch.  Its input
    may itself be a list of in-process replicas.  In a real distributed run,
    every process adds its own local microbatches and the same packed
    ``process_group``/``all_reduce`` reduction is used by all processes.
    """

    def __init__(
        self,
        eps: float = 1e-5,
        momentum: Optional[float] = 0.1,
        *,
        process_group: Any = None,
        all_reduce: Optional[Callable[[Tensor], Optional[Tensor]]] = None,
        reducer: Any = None,
        world_size: Optional[int] = None,
        num_replicas: Optional[int] = None,
        rank: Optional[int] = None,
    ) -> None:
        self.eps = float(eps)
        self.momentum = momentum
        self.process_group = process_group
        self.all_reduce = all_reduce
        self.reducer = reducer
        self.world_size = world_size if world_size is not None else num_replicas
        self.rank = rank
        self._steps: List[Any] = []

    @property
    def num_steps(self) -> int:
        return len(self._steps)

    def __len__(self) -> int:
        return len(self._steps)

    def add_step(self, inputs: Any, masks: Any = None) -> "MaskedNormAccumulator":
        if inputs is None:
            raise ValueError("inputs must not be None")
        self._steps.append((inputs, masks))
        return self

    def add(self, input: Any, mask: Any = None) -> "MaskedNormAccumulator":
        return self.add_step(input, mask)

    def add_microbatch(
        self, input: Any, mask: Any = None
    ) -> "MaskedNormAccumulator":
        return self.add_step(input, mask)

    add_replica = add_microbatch
    accumulate = add_microbatch

    def add_replicas(
        self, inputs: Any, masks: Any = None
    ) -> "MaskedNormAccumulator":
        return self.add_step(inputs, masks)

    def reset(self) -> None:
        self._steps.clear()

    def finalize(
        self,
        weight: Optional[Tensor] = None,
        bias: Optional[Tensor] = None,
        running_mean: Optional[Tensor] = None,
        running_var: Optional[Tensor] = None,
        *,
        training: bool = True,
        update_running_stats: bool = True,
        num_batches_tracked: Optional[Tensor] = None,
        return_stats: bool = False,
        return_running_stats: Optional[bool] = None,
        gamma: Optional[Tensor] = None,
        beta: Optional[Tensor] = None,
        clear: bool = True,
    ) -> Any:
        if not self._steps:
            raise RuntimeError("finalize() called without any accumulated steps")

        if gamma is not None:
            if weight is not None:
                raise ValueError("provide only one of weight and gamma")
            weight = gamma
        if beta is not None:
            if bias is not None:
                raise ValueError("provide only one of bias and beta")
            bias = beta

        step_inputs = [step[0] for step in self._steps]
        step_masks = [step[1] for step in self._steps]
        result: MaskedBatchNormResult = masked_batch_norm(
            step_inputs,
            step_masks,
            weight=weight,
            bias=bias,
            running_mean=running_mean,
            running_var=running_var,
            eps=self.eps,
            momentum=self.momentum,
            training=training,
            process_group=self.process_group,
            all_reduce=self.all_reduce,
            reducer=self.reducer,
            world_size=self.world_size,
            rank=self.rank,
            update_running_stats=update_running_stats,
            num_batches_tracked=num_batches_tracked,
            return_stats=True,
        )
        if clear:
            self.reset()
        if return_running_stats is not None:
            return_stats = bool(return_running_stats)
        return result if return_stats else result.output

    compute = finalize
    flush = finalize


def masked_batch_norm_accumulated(
    microbatches: Sequence[Any],
    masks: Any = None,
    weight: Optional[Tensor] = None,
    bias: Optional[Tensor] = None,
    running_mean: Optional[Tensor] = None,
    running_var: Optional[Tensor] = None,
    eps: float = 1e-5,
    momentum: Optional[float] = 0.1,
    training: bool = True,
    *,
    process_group: Any = None,
    all_reduce: Optional[Callable[[Tensor], Optional[Tensor]]] = None,
    reducer: Any = None,
    world_size: Optional[int] = None,
    num_replicas: Optional[int] = None,
    rank: Optional[int] = None,
    update_running_stats: bool = True,
    num_batches_tracked: Optional[Tensor] = None,
    return_stats: bool = False,
    return_running_stats: Optional[bool] = None,
    gamma: Optional[Tensor] = None,
    beta: Optional[Tensor] = None,
    clear: bool = True,
) -> Any:
    """Normalize a sequence of microbatches as one global batch.

    ``microbatches`` is a sequence of local microbatches.  A microbatches item
    can be a tensor or a list/tuple of in-process replicas.  The returned value
    is a list with one output entry per microbatch (or a
    :class:`MaskedBatchNormResult` when ``return_stats=True``).
    """

    stacked_steps = (
        isinstance(microbatches, Tensor) and microbatches.dim() == 5
    )
    if stacked_steps:
        steps = list(microbatches.unbind(0))
    elif isinstance(microbatches, Tensor):
        steps = [microbatches]
    else:
        steps = list(microbatches)
    if not steps:
        raise ValueError("microbatches must contain at least one step")

    if (
        stacked_steps
        and isinstance(masks, Tensor)
        and masks.dim() in (4, 5)
        and masks.shape[0] == len(steps)
    ):
        step_masks = list(masks.unbind(0))
    elif masks is None:
        step_masks = [None] * len(steps)
    elif isinstance(masks, Tensor):
        step_masks = [masks] * len(steps)
    else:
        if not isinstance(masks, (list, tuple)):
            raise TypeError("masks must be a tensor or a sequence of masks")
        if len(masks) != len(steps):
            raise ValueError("microbatches and masks must have matching lengths")
        step_masks = list(masks)

    accumulator = MaskedNormAccumulator(
        eps=eps,
        momentum=momentum,
        process_group=process_group,
        all_reduce=all_reduce,
        reducer=reducer,
        world_size=world_size,
        num_replicas=num_replicas,
        rank=rank,
    )
    for step, step_mask in zip(steps, step_masks):
        accumulator.add_step(step, step_mask)
    return accumulator.finalize(
        weight=weight,
        bias=bias,
        running_mean=running_mean,
        running_var=running_var,
        training=training,
        update_running_stats=update_running_stats,
        num_batches_tracked=num_batches_tracked,
        return_stats=return_stats,
        return_running_stats=return_running_stats,
        gamma=gamma,
        beta=beta,
        clear=clear,
    )


def distributed_masked_batch_norm_accumulated(*args, **kwargs):
    """Alias for :func:`masked_batch_norm_accumulated`."""

    return masked_batch_norm_accumulated(*args, **kwargs)


__all__ = [
    "MaskedNormAccumulator",
    "distributed_masked_batch_norm_accumulated",
    "masked_batch_norm_accumulated",
]
