"""Grouped min/max observers and observer-state synchronization."""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Optional, Sequence, Tuple, Union

import torch
import torch.nn as nn

from .core import (
    _canonical_dim,
    _reduce_group_stats,
    calibrate_grouped,
    compute_qparams_from_stats,
    fake_quantize_with_qparams,
    group_view,
    grouped_fake_quantize,
    normalize_group_size,
    prepare_valid_mask,
    resolve_quant_range,
    resolve_symmetry,
)
from .types import FakeQuantResult, GroupedQParams


@dataclass
class GroupedObserverState:
    """Mergeable per-group calibration statistics.

    Merging is associative and commutative: min/max use element-wise ``min``
    and ``max`` and counts use integer addition.  Consequently the final
    statistics do not depend on shard order or the number of padded elements.
    """

    min_values: torch.Tensor
    max_values: torch.Tensor
    counts: torch.Tensor
    group_size: int
    dim: int
    quant_min: int
    quant_max: int
    symmetric: bool
    fallback_scale: float = 1.0
    tie_eps: float = 1e-6
    rounding: str = "half_even"
    reduce_dims: Optional[Union[str, int, Sequence[int]]] = "all"
    metadata: dict = field(default_factory=dict)

    def __post_init__(self) -> None:
        if self.min_values.shape != self.max_values.shape:
            raise ValueError("min_values and max_values must have the same shape")
        if self.min_values.shape != self.counts.shape:
            raise ValueError("positional statistics and counts must have the same shape")
        if self.min_values.numel() == 0:
            raise ValueError("observer state must contain at least one group")

    @property
    def shape(self) -> Tuple[int, ...]:
        return tuple(self.min_values.shape)

    @property
    def num_groups(self) -> int:
        return int(self.min_values.shape[-1])

    def clone(self) -> "GroupedObserverState":
        return GroupedObserverState(
            min_values=self.min_values.clone(),
            max_values=self.max_values.clone(),
            counts=self.counts.clone(),
            group_size=self.group_size,
            dim=self.dim,
            quant_min=self.quant_min,
            quant_max=self.quant_max,
            symmetric=self.symmetric,
            fallback_scale=self.fallback_scale,
            tie_eps=self.tie_eps,
            rounding=self.rounding,
            reduce_dims=self.reduce_dims,
            metadata=dict(self.metadata),
        )

    def to(self, device: Optional[torch.device] = None) -> "GroupedObserverState":
        return GroupedObserverState(
            min_values=self.min_values.to(device=device),
            max_values=self.max_values.to(device=device),
            counts=self.counts.to(device=device),
            group_size=self.group_size,
            dim=self.dim,
            quant_min=self.quant_min,
            quant_max=self.quant_max,
            symmetric=self.symmetric,
            fallback_scale=self.fallback_scale,
            tie_eps=self.tie_eps,
            rounding=self.rounding,
            reduce_dims=self.reduce_dims,
            metadata=dict(self.metadata),
        )

    def trimmed(self) -> "GroupedObserverState":
        """Drop fully-padding groups at the tail of the group grid.

        A real all-zero group has ``count > 0`` and is therefore never removed.
        Only groups containing no valid element at all are treated as padding.
        """

        counts = self.counts
        if counts.ndim == 0:
            return self.clone()
        flat = counts.reshape(-1, int(counts.shape[-1]))
        used = (flat > 0).any(dim=0)
        if not bool(used.any()):
            return self.clone()
        last_used = int(torch.nonzero(used, as_tuple=False).max().item()) + 1
        if last_used >= int(counts.shape[-1]):
            return self.clone()
        index = (slice(None),) * (counts.ndim - 1) + (slice(0, last_used),)
        return GroupedObserverState(
            min_values=self.min_values[index],
            max_values=self.max_values[index],
            counts=self.counts[index],
            group_size=self.group_size,
            dim=self.dim,
            quant_min=self.quant_min,
            quant_max=self.quant_max,
            symmetric=self.symmetric,
            fallback_scale=self.fallback_scale,
            tie_eps=self.tie_eps,
            rounding=self.rounding,
            reduce_dims=self.reduce_dims,
            metadata=dict(self.metadata),
        )

    def qparams(self) -> GroupedQParams:
        return compute_qparams_from_stats(
            self.min_values,
            self.max_values,
            self.counts,
            symmetric=self.symmetric,
            quant_min=self.quant_min,
            quant_max=self.quant_max,
            group_size=self.group_size,
            dim=self.dim,
            fallback_scale=self.fallback_scale,
            tie_eps=self.tie_eps,
            rounding=self.rounding,
        )

    calculate_qparams = qparams

    def merge(self, *others: "GroupedObserverState") -> "GroupedObserverState":
        return merge_states(self, *others)


def _check_compatible(states: Sequence[GroupedObserverState]) -> None:
    first = states[0]
    for state in states[1:]:
        for name in ("group_size", "dim", "quant_min", "quant_max", "symmetric"):
            if getattr(first, name) != getattr(state, name):
                raise ValueError(
                    f"cannot merge observer states with different {name}: "
                    f"{getattr(first, name)!r} vs {getattr(state, name)!r}"
                )


def merge_states(*states: GroupedObserverState) -> GroupedObserverState:
    if not states:
        raise ValueError("merge_states requires at least one state")
    _check_compatible(states)

    candidates = [state.trimmed() for state in states]
    nonempty = [state for state in candidates if bool((state.counts > 0).any())]
    if nonempty:
        candidates = nonempty
    shapes = {tuple(state.shape) for state in candidates}
    if len(shapes) != 1:
        # If trimming did not make the grids comparable, report the actual
        # shapes; silently expanding a group grid would corrupt statistics.
        raise ValueError(f"cannot merge observer states with shapes {sorted(shapes)}")

    dtype = candidates[0].min_values.dtype
    for state in candidates[1:]:
        dtype = torch.promote_types(dtype, state.min_values.dtype)
    device = candidates[0].min_values.device

    min_values = candidates[0].min_values.to(device=device, dtype=dtype)
    max_values = candidates[0].max_values.to(device=device, dtype=dtype)
    counts = candidates[0].counts.to(device=device, dtype=torch.int64)
    for state in candidates[1:]:
        min_values = torch.minimum(
            min_values, state.min_values.to(device=device, dtype=dtype)
        )
        max_values = torch.maximum(
            max_values, state.max_values.to(device=device, dtype=dtype)
        )
        counts = counts + state.counts.to(device=device, dtype=torch.int64)

    first = candidates[0]
    return GroupedObserverState(
        min_values=min_values,
        max_values=max_values,
        counts=counts,
        group_size=first.group_size,
        dim=first.dim,
        quant_min=first.quant_min,
        quant_max=first.quant_max,
        symmetric=first.symmetric,
        fallback_scale=first.fallback_scale,
        tie_eps=first.tie_eps,
        rounding=first.rounding,
        reduce_dims=first.reduce_dims,
        metadata=dict(first.metadata),
    )


class GroupedMinMaxObserver:
    """Accumulate grouped calibration statistics over one or more data paths."""

    def __init__(
        self,
        group_size: Optional[int] = None,
        *,
        dim: int = -1,
        group_dim: Optional[int] = None,
        symmetric: Optional[bool] = None,
        symmetry: Optional[bool] = None,
        qscheme: Optional[str] = None,
        num_bits: int = 8,
        n_bits: Optional[int] = None,
        signed: Optional[bool] = None,
        quant_min: Optional[int] = None,
        quant_max: Optional[int] = None,
        qmin: Optional[int] = None,
        qmax: Optional[int] = None,
        dtype: Optional[Union[str, torch.dtype]] = None,
        reduce_dims: Optional[Union[str, int, Sequence[int]]] = "all",
        fallback_scale: float = 1.0,
        tie_eps: float = 1e-6,
        rounding: str = "half_even",
        trim_padding_groups: bool = True,
    ) -> None:
        if group_dim is not None:
            dim = group_dim
        if n_bits is not None:
            num_bits = int(n_bits)
        if quant_min is None:
            quant_min = qmin
        if quant_max is None:
            quant_max = qmax
        self.group_size = group_size
        self.dim = int(dim)
        self.symmetric = resolve_symmetry(symmetric, symmetry, qscheme)
        (
            self.quant_min,
            self.quant_max,
            _,
        ) = resolve_quant_range(
            num_bits=num_bits,
            signed=signed,
            quant_min=quant_min,
            quant_max=quant_max,
            dtype=dtype,
        )
        self.reduce_dims = reduce_dims
        self.fallback_scale = float(fallback_scale)
        self.tie_eps = float(tie_eps)
        self.rounding = str(rounding)
        self.trim_padding_groups = bool(trim_padding_groups)
        self._state: Optional[GroupedObserverState] = None
        self._observed_shape: Optional[Tuple[int, ...]] = None
        self._resolved_group_size: Optional[int] = None
        self._resolved_dim: Optional[int] = None

    @property
    def state(self) -> Optional[GroupedObserverState]:
        return self._state

    def reset(self) -> "GroupedMinMaxObserver":
        self._state = None
        self._observed_shape = None
        self._resolved_group_size = None
        self._resolved_dim = None
        return self

    def observe(
        self,
        input: torch.Tensor,
        *,
        mask: Optional[torch.Tensor] = None,
        valid_mask: Optional[torch.Tensor] = None,
        padding_mask: Optional[torch.Tensor] = None,
        lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
        valid_lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
    ) -> "GroupedMinMaxObserver":
        if input is None or not torch.is_tensor(input):
            raise TypeError("observe expects a torch.Tensor")
        if input.numel() == 0:
            raise ValueError("cannot observe an empty tensor")
        if lengths is None:
            lengths = valid_lengths

        dim = _canonical_dim(self.dim, input.ndim)
        group_size = normalize_group_size(self.group_size, input.shape[dim])
        valid = prepare_valid_mask(
            input,
            mask=mask,
            valid_mask=valid_mask,
            padding_mask=padding_mask,
            lengths=lengths,
            dim=dim,
        )
        grouped_values, grouped_valid, _, _, _ = group_view(
            input.detach(),
            valid & torch.isfinite(input),
            dim=dim,
            group_size=group_size,
        )
        min_values, max_values, counts = _reduce_group_stats(
            grouped_values,
            grouped_valid,
            dim=dim,
            reduce_dims=self.reduce_dims,
            original_ndim=input.ndim,
        )
        new_state = GroupedObserverState(
            min_values=min_values,
            max_values=max_values,
            counts=counts,
            group_size=group_size,
            dim=dim,
            quant_min=self.quant_min,
            quant_max=self.quant_max,
            symmetric=self.symmetric,
            fallback_scale=self.fallback_scale,
            tie_eps=self.tie_eps,
            rounding=self.rounding,
            reduce_dims=self.reduce_dims,
            metadata={"input_dtype": str(input.dtype)},
        )
        if self.trim_padding_groups:
            new_state = new_state.trimmed()

        if self._state is None:
            self._state = new_state
        else:
            self._state = merge_states(self._state, new_state)

        self._observed_shape = tuple(input.shape)
        self._resolved_group_size = group_size
        self._resolved_dim = dim
        return self

    update = observe

    def qparams(self) -> GroupedQParams:
        if self._state is None:
            raise RuntimeError("observer has not seen any data")
        return self._state.qparams()

    calculate_qparams = qparams
    get_qparams = qparams
    finalize = qparams

    def get_state(self) -> Optional[GroupedObserverState]:
        return self._state

    def __call__(
        self,
        input: torch.Tensor,
        *,
        mask: Optional[torch.Tensor] = None,
        valid_mask: Optional[torch.Tensor] = None,
        padding_mask: Optional[torch.Tensor] = None,
        lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
        valid_lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
    ) -> GroupedQParams:
        self.observe(
            input,
            mask=mask,
            valid_mask=valid_mask,
            padding_mask=padding_mask,
            lengths=lengths,
            valid_lengths=valid_lengths,
        )
        return self.qparams()

    def fake_quantize(
        self,
        input: torch.Tensor,
        *,
        mask: Optional[torch.Tensor] = None,
        valid_mask: Optional[torch.Tensor] = None,
        padding_mask: Optional[torch.Tensor] = None,
        lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
        valid_lengths: Optional[Union[int, Sequence[int], torch.Tensor]] = None,
        ste: bool = True,
        return_result: bool = False,
    ):
        params = self.qparams()
        return fake_quantize_with_qparams(
            input,
            params.scale,
            params.zero_point,
            group_size=params.group_size,
            dim=params.dim,
            quant_min=params.quant_min,
            quant_max=params.quant_max,
            symmetric=params.symmetric,
            mask=mask,
            valid_mask=valid_mask,
            padding_mask=padding_mask,
            lengths=lengths,
            valid_lengths=valid_lengths,
            tie_eps=self.tie_eps,
            rounding=self.rounding,
            ste=ste,
            return_result=return_result,
        )

    def merge_(self, other: "GroupedMinMaxObserver") -> "GroupedMinMaxObserver":
        if self._state is None and other._state is None:
            return self
        if self._state is None:
            self._state = other._state.clone() if other._state is not None else None
        elif other._state is not None:
            self._state = merge_states(self._state, other._state)
        return self

    def merged(self, *others: "GroupedMinMaxObserver") -> "GroupedMinMaxObserver":
        result = GroupedMinMaxObserver(
            group_size=self.group_size,
            dim=self.dim,
            symmetric=self.symmetric,
            num_bits=8,
            quant_min=self.quant_min,
            quant_max=self.quant_max,
            reduce_dims=self.reduce_dims,
            fallback_scale=self.fallback_scale,
            tie_eps=self.tie_eps,
            rounding=self.rounding,
            trim_padding_groups=self.trim_padding_groups,
        )
        result.merge_(self)
        for observer in others:
            result.merge_(observer)
        return result


def merge_observers(*observers: GroupedMinMaxObserver) -> GroupedMinMaxObserver:
    if not observers:
        raise ValueError("merge_observers requires at least one observer")
    return observers[0].merged(*observers[1:])


align_observers = merge_observers


def synchronize_state(
    state: GroupedObserverState,
    process_group=None,
) -> GroupedObserverState:
    """All-reduce observer statistics so every replica sees identical values."""

    distributed = getattr(torch, "distributed", None)
    if (
        distributed is None
        or not distributed.is_available()
        or not distributed.is_initialized()
    ):
        return state.clone()

    min_values = state.min_values.clone()
    max_values = state.max_values.clone()
    counts = state.counts.to(torch.int64).clone()

    # Gloo provides MAX and SUM on CPU.  MIN is expressed as MAX(-min), which
    # also handles empty groups whose statistic is +inf.
    neg_min = -min_values
    distributed.all_reduce(
        neg_min, op=distributed.ReduceOp.MAX, group=process_group
    )
    distributed.all_reduce(
        max_values, op=distributed.ReduceOp.MAX, group=process_group
    )
    distributed.all_reduce(
        counts, op=distributed.ReduceOp.SUM, group=process_group
    )
    return GroupedObserverState(
        min_values=(-neg_min).to(state.min_values.dtype),
        max_values=max_values,
        counts=counts,
        group_size=state.group_size,
        dim=state.dim,
        quant_min=state.quant_min,
        quant_max=state.quant_max,
        symmetric=state.symmetric,
        fallback_scale=state.fallback_scale,
        tie_eps=state.tie_eps,
        rounding=state.rounding,
        reduce_dims=state.reduce_dims,
        metadata=dict(state.metadata),
    )


def synchronize_observer(
    observer: GroupedMinMaxObserver,
    process_group=None,
) -> GroupedMinMaxObserver:
    if observer.state is not None:
        observer._state = synchronize_state(observer.state, process_group)
    return observer


synchronize_observers = synchronize_observer
GroupedObserver = GroupedMinMaxObserver
MinMaxObserver = GroupedMinMaxObserver


class GroupedFakeQuant(nn.Module):
    """``nn.Module`` wrapper around the grouped calibration/fake-quant pair."""

    def __init__(
        self,
        group_size: Optional[int] = None,
        *,
        dim: int = -1,
        group_dim: Optional[int] = None,
        symmetric: Optional[bool] = None,
        symmetry: Optional[bool] = None,
        qscheme: Optional[str] = None,
        num_bits: int = 8,
        n_bits: Optional[int] = None,
        signed: Optional[bool] = None,
        quant_min: Optional[int] = None,
        quant_max: Optional[int] = None,
        qmin: Optional[int] = None,
        qmax: Optional[int] = None,
        dtype: Optional[Union[str, torch.dtype]] = None,
        reduce_dims: Optional[Union[str, int, Sequence[int]]] = "all",
        fallback_scale: float = 1.0,
        tie_eps: float = 1e-6,
        rounding: str = "half_even",
        ste: bool = True,
    ) -> None:
        super().__init__()
        if group_dim is not None:
            dim = group_dim
        self.group_size = group_size
        self.dim = int(dim)
        self.symmetric = symmetric
        self.symmetry = symmetry
        self.qscheme = qscheme
        self.num_bits = int(num_bits)
        if n_bits is not None:
            self.num_bits = int(n_bits)
        self.signed = signed
        self.quant_min = quant_min if quant_min is not None else qmin
        self.quant_max = quant_max if quant_max is not None else qmax
        self.dtype = dtype
        self.reduce_dims = reduce_dims
        self.fallback_scale = float(fallback_scale)
        self.tie_eps = float(tie_eps)
        self.rounding = str(rounding)
        self.ste = bool(ste)

    def _kwargs(self) -> dict:
        return dict(
            dim=self.dim,
            symmetric=self.symmetric,
            symmetry=self.symmetry,
            qscheme=self.qscheme,
            num_bits=self.num_bits,
            signed=self.signed,
            quant_min=self.quant_min,
            quant_max=self.quant_max,
            dtype=self.dtype,
            reduce_dims=self.reduce_dims,
            fallback_scale=self.fallback_scale,
            tie_eps=self.tie_eps,
            rounding=self.rounding,
        )

    def calibrate(self, input: torch.Tensor, **kwargs) -> GroupedQParams:
        options = self._kwargs()
        options.update(kwargs)
        return calibrate_grouped(input, self.group_size, **options)

    def forward(self, input: torch.Tensor, **kwargs) -> torch.Tensor:
        options = self._kwargs()
        options.setdefault("ste", self.ste)
        options.update(kwargs)
        return grouped_fake_quantize(input, self.group_size, **options)

    def result(self, input: torch.Tensor, **kwargs) -> FakeQuantResult:
        options = self._kwargs()
        options.setdefault("ste", self.ste)
        options.update(kwargs)
        options["return_result"] = True
        return grouped_fake_quantize(input, self.group_size, **options)

    def fake_quantize(self, input: torch.Tensor, **kwargs):
        return self.forward(input, **kwargs)


GroupedFakeQuantizer = GroupedFakeQuant
GroupedFakeQuantize = GroupedFakeQuant
GroupedQuantizer = GroupedFakeQuant
FakeQuantize = GroupedFakeQuant
FakeQuant = GroupedFakeQuant
FakeQuantizer = GroupedFakeQuant
