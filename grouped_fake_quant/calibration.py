"""Multi-path calibration coordination helpers."""

from __future__ import annotations

from typing import Iterable, Optional, Sequence, Union

import torch

from .core import calibrate_grouped, grouped_fake_quantize
from .observers import (
    GroupedMinMaxObserver,
    GroupedObserverState,
    merge_observers,
    merge_states,
    synchronize_observer,
    synchronize_state,
)
from .types import GroupedQParams


class CalibrationCoordinator:
    """Accumulate observations from several replicas or calibration paths.

    Statistics are merged with element-wise min/max and integer count
    addition.  This is independent of registration order, shard count, and the
    amount of zero padding, provided padding positions are marked with a mask
    or ``lengths``.
    """

    def __init__(
        self,
        group_size: Optional[int] = None,
        *,
        dim: int = -1,
        group_dim: Optional[int] = None,
        **observer_kwargs,
    ) -> None:
        if group_dim is not None:
            dim = group_dim
        self.observer = GroupedMinMaxObserver(
            group_size=group_size,
            dim=dim,
            **observer_kwargs,
        )

    def add(
        self,
        input: torch.Tensor,
        *,
        mask: Optional[torch.Tensor] = None,
        valid_mask: Optional[torch.Tensor] = None,
        padding_mask: Optional[torch.Tensor] = None,
        lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
        valid_lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
    ) -> "CalibrationCoordinator":
        self.observer.observe(
            input,
            mask=mask,
            valid_mask=valid_mask,
            padding_mask=padding_mask,
            lengths=lengths,
            valid_lengths=valid_lengths,
        )
        return self

    register = add
    update = add
    observe = add

    def add_state(self, state: GroupedObserverState) -> "CalibrationCoordinator":
        if self.observer._state is None:
            self.observer._state = state.trimmed().clone()
        else:
            self.observer._state = merge_states(
                self.observer._state, state
            )
        return self

    def add_observer(
        self, observer: GroupedMinMaxObserver
    ) -> "CalibrationCoordinator":
        if observer.state is not None:
            self.add_state(observer.state)
        return self

    def state(
        self,
        *,
        synchronize: bool = False,
        process_group=None,
    ) -> GroupedObserverState:
        if self.observer._state is None:
            raise RuntimeError("no calibration observations have been registered")
        state = self.observer._state
        if synchronize:
            state = synchronize_state(state, process_group)
            self.observer._state = state
        return state

    def qparams(
        self,
        *,
        synchronize: bool = False,
        process_group=None,
    ) -> GroupedQParams:
        return self.state(
            synchronize=synchronize, process_group=process_group
        ).qparams()

    finalize = qparams
    calculate_qparams = qparams

    def synchronize(self, process_group=None) -> "CalibrationCoordinator":
        synchronize_observer(self.observer, process_group)
        return self

    def fake_quantize(self, input: torch.Tensor, **kwargs):
        params = self.qparams()
        kwargs.setdefault("group_size", params.group_size)
        kwargs.setdefault("dim", params.dim)
        kwargs.setdefault("quant_min", params.quant_min)
        kwargs.setdefault("quant_max", params.quant_max)
        kwargs.setdefault("symmetric", params.symmetric)
        return _apply(input, params, **kwargs)


def _apply(input: torch.Tensor, params: GroupedQParams, **kwargs):
    from .core import apply_qparams

    kwargs.pop("group_size", None)
    kwargs.pop("quant_min", None)
    kwargs.pop("quant_max", None)
    kwargs.pop("symmetric", None)
    return apply_qparams(input, params, **kwargs)


def _split_observation(item):
    if isinstance(item, dict):
        return item.get("input", item.get("x")), item
    if isinstance(item, (tuple, list)):
        if len(item) == 1:
            return item[0], {}
        if len(item) == 2:
            tensor, second = item
            if isinstance(second, torch.Tensor):
                if second.dtype == torch.bool:
                    return tensor, {"mask": second}
                if tuple(second.shape) == tuple(tensor.shape):
                    return tensor, {"mask": second}
            if isinstance(second, (int, float)):
                return tensor, {"lengths": second}
            return tensor, {"lengths": second}
    return item, {}


def calibrate_from_shards(
    shards: Iterable,
    group_size: Optional[int] = None,
    *,
    dim: int = -1,
    group_dim: Optional[int] = None,
    return_observer: bool = False,
    synchronize: bool = False,
    process_group=None,
    **observer_kwargs,
) -> Union[GroupedQParams, GroupedMinMaxObserver]:
    """Calibrate over a set of shards, masks, and padding lengths."""

    if group_dim is not None:
        dim = group_dim
    observer = GroupedMinMaxObserver(
        group_size=group_size,
        dim=dim,
        **observer_kwargs,
    )
    for item in shards:
        tensor, options = _split_observation(item)
        mask = options.get("mask", options.get("valid_mask"))
        padding_mask = options.get("padding_mask")
        lengths = options.get("lengths", options.get("valid_lengths"))
        observer.observe(
            tensor,
            mask=mask,
            padding_mask=padding_mask,
            lengths=lengths,
        )
    if synchronize:
        synchronize_observer(observer, process_group)
    if return_observer:
        return observer
    return observer.qparams()


def align_observer_states(*states: GroupedObserverState) -> GroupedObserverState:
    return merge_states(*states)


def align_qparams_from_observers(
    *observers: GroupedMinMaxObserver,
) -> GroupedQParams:
    return merge_observers(*observers).qparams()
