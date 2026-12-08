"""Heterogeneous multi-tenant LoRA batch routing for CPU PyTorch engines.

The module provides a single importable routing surface for mixed LoRA batches:

* variable-rank / variable-scaling adapters in arbitrary request order;
* adapter-free passthrough requests and rank-zero empty adapters;
* one packed bypass route and one numerically corresponding merged-weight route;
* per-adapter autograd graphs and tenant-local parameter collections;
* reversible, guarded merge/unmerge helpers for an existing ``nn.Linear``.

The hot path groups adapter slots by rank and uses batched GEMMs.  Tokens remain
in their original request order, so outputs can be returned per request without
relying on caller-side sorting.
"""

from __future__ import annotations

import math
from contextlib import contextmanager
from dataclasses import dataclass, field
from enum import Enum
from typing import Any, Iterator, Mapping, Optional, Sequence, Union

import torch
import torch.nn as nn
import torch.nn.functional as F

__all__ = [
    "RouteMode",
    "LoRAAdapter",
    "LoRARequest",
    "RouteResult",
    "HeteroLoRARouter",
    "MultiTenantLoRARouter",
    "LoRARouter",
    "MultiTenantLoRABatchRouter",
    "HeterogeneousLoRARouter",
    "LoRABatchRouter",
    "MultiLoRARouter",
    "MultiLoRALinear",
    "HeteroLoRALinear",
    "merge_weights",
    "unmerge_weights",
    "merge_adapter_copy",
    "merge_adapter_inplace",
    "MergeHandle",
    "merged_adapter_context",
    "assert_finite_tensor",
    "route_lora_batch",
]

__version__ = "1.0.0"


class RouteMode(str, Enum):
    """Execution modes supported by the router."""

    BYPASS = "bypass"
    MERGE = "merge"

    @classmethod
    def coerce(cls, value: Union["RouteMode", str]) -> "RouteMode":
        if isinstance(value, RouteMode):
            return value
        if not isinstance(value, str):
            raise TypeError(f"mode must be RouteMode or str, got {type(value)!r}")
        try:
            return cls(value.strip().lower())
        except ValueError as exc:
            raise ValueError(
                f"unknown route mode {value!r}; expected 'bypass' or 'merge'"
            ) from exc


def _finite_float(value: Any, name: str) -> float:
    try:
        result = float(value)
    except (TypeError, ValueError) as exc:
        raise TypeError(f"{name} must be a real number, got {value!r}") from exc
    if not math.isfinite(result):
        raise ValueError(f"{name} must be finite, got {value!r}")
    return result


def assert_finite_tensor(tensor: torch.Tensor, name: str = "tensor") -> None:
    """Raise ``FloatingPointError`` if a floating tensor contains NaN/Inf."""
    if torch.is_floating_point(tensor) and not bool(torch.isfinite(tensor).all()):
        raise FloatingPointError(f"{name} contains NaN or Inf")


def _check_base_weight(
    base_weight: torch.Tensor, out_features: int, in_features: int
) -> None:
    if not isinstance(base_weight, torch.Tensor):
        raise TypeError("base_weight must be a torch.Tensor")
    expected = (int(out_features), int(in_features))
    if tuple(base_weight.shape) != expected:
        raise ValueError(
            f"base_weight shape {tuple(base_weight.shape)} is incompatible with "
            f"out_features={out_features}, in_features={in_features}; expected {expected}"
        )


class LoRAAdapter(nn.Module):
    """A standard rank-``r`` LoRA pair with an explicit scaling coefficient.

    ``lora_A`` has shape ``(rank, in_features)`` and ``lora_B`` has shape
    ``(out_features, rank)``.  Rank zero is a valid empty adapter: both factors
    have a zero rank dimension and contribute exactly zero.
    """

    def __init__(
        self,
        in_features: int,
        out_features: int,
        rank: int,
        scaling: float = 1.0,
        *,
        alpha: Optional[float] = None,
        initialize: bool = True,
        device: Optional[torch.device] = None,
        dtype: Optional[torch.dtype] = None,
    ) -> None:
        super().__init__()
        self.in_features = int(in_features)
        self.out_features = int(out_features)
        self.rank = int(rank)
        if self.in_features <= 0 or self.out_features <= 0:
            raise ValueError("in_features and out_features must be positive")
        if self.rank < 0:
            raise ValueError(f"LoRA rank must be non-negative, got {self.rank}")
        if alpha is not None:
            scaling = 0.0 if self.rank == 0 else float(alpha) / self.rank
        self.scaling = _finite_float(scaling, "scaling")

        self.lora_A = nn.Parameter(
            torch.empty(
                (self.rank, self.in_features), device=device, dtype=dtype
            )
        )
        self.lora_B = nn.Parameter(
            torch.zeros(
                (self.out_features, self.rank), device=device, dtype=dtype
            )
        )
        if initialize and self.rank > 0:
            nn.init.kaiming_uniform_(self.lora_A, a=math.sqrt(5))

    @classmethod
    def from_tensors(
        cls,
        lora_A: torch.Tensor,
        lora_B: torch.Tensor,
        scaling: float = 1.0,
        *,
        alpha: Optional[float] = None,
    ) -> "LoRAAdapter":
        """Construct an adapter from existing ``A`` and ``B`` weight tensors."""
        if not isinstance(lora_A, torch.Tensor) or not isinstance(
            lora_B, torch.Tensor
        ):
            raise TypeError("lora_A and lora_B must be torch.Tensor objects")
        if lora_A.ndim != 2 or lora_B.ndim != 2:
            raise ValueError("lora_A and lora_B must be two-dimensional")
        rank_a, in_features = lora_A.shape
        out_features, rank_b = lora_B.shape
        if rank_a != rank_b:
            raise ValueError(
                f"rank mismatch: lora_A rank={rank_a}, lora_B rank={rank_b}"
            )
        adapter = cls(
            int(in_features),
            int(out_features),
            int(rank_a),
            scaling=scaling,
            alpha=alpha,
            initialize=False,
            device=lora_A.device,
            dtype=lora_A.dtype,
        )
        adapter.lora_A = (
            lora_A if isinstance(lora_A, nn.Parameter) else nn.Parameter(lora_A)
        )
        adapter.lora_B = (
            lora_B if isinstance(lora_B, nn.Parameter) else nn.Parameter(lora_B)
        )
        return adapter

    def delta_weight(self, scaling: Optional[float] = None) -> torch.Tensor:
        """Return ``scale * B @ A`` with shape ``(out_features, in_features)``."""
        scale = self.scaling if scaling is None else _finite_float(scaling, "scaling")
        return scale * torch.matmul(self.lora_B, self.lora_A)

    def bypass(
        self, x: torch.Tensor, scaling: Optional[float] = None
    ) -> torch.Tensor:
        """Compute the standalone bypass delta for arbitrary leading dimensions."""
        if x.shape[-1] != self.in_features:
            raise ValueError(
                f"input last dimension {x.shape[-1]} != adapter in_features "
                f"{self.in_features}"
            )
        scale = self.scaling if scaling is None else _finite_float(scaling, "scaling")
        output_shape = (*x.shape[:-1], self.out_features)
        if self.rank == 0 or scale == 0.0:
            return torch.zeros(output_shape, dtype=x.dtype, device=x.device)
        hidden = F.linear(x, self.lora_A)
        delta = F.linear(hidden, self.lora_B)
        return delta * scale

    def merged_weight(
        self, base_weight: torch.Tensor, scaling: Optional[float] = None
    ) -> torch.Tensor:
        """Return the effective weight after merging this adapter into ``base_weight``."""
        _check_base_weight(base_weight, self.out_features, self.in_features)
        return base_weight + self.delta_weight(scaling)

    def extra_repr(self) -> str:
        return (
            f"rank={self.rank}, in_features={self.in_features}, "
            f"out_features={self.out_features}, scaling={self.scaling:g}"
        )


@dataclass(eq=False)
class LoRARequest:
    """One routed request.

    ``input`` may have any leading shape; its last dimension must equal the
    router's ``in_features``.  It is flattened to token rows internally and the
    returned output restores the original leading shape.

    Either ``adapter_id`` (resolved by a :class:`HeteroLoRARouter`) or a direct
    ``adapter`` may be supplied.  ``scaling`` overrides the adapter's coefficient
    for this request only.
    """

    request_id: str
    input: torch.Tensor
    adapter_id: Optional[str] = None
    tenant_id: Optional[str] = None
    scaling: Optional[float] = None
    adapter: Optional[LoRAAdapter] = None
    metadata: dict[str, Any] = field(default_factory=dict)

    def __post_init__(self) -> None:
        if not isinstance(self.request_id, str) or not self.request_id:
            raise ValueError("request_id must be a non-empty string")
        if not isinstance(self.input, torch.Tensor):
            raise TypeError(f"request {self.request_id!r} input must be a Tensor")
        if self.input.ndim < 1:
            raise ValueError(f"request {self.request_id!r} input must have a feature dimension")
        if self.scaling is not None:
            self.scaling = _finite_float(self.scaling, "request scaling")
        if self.adapter is not None and not isinstance(self.adapter, LoRAAdapter):
            raise TypeError(f"request {self.request_id!r} adapter must be LoRAAdapter")


@dataclass
class RouteResult:
    """Packed and per-request outputs of one mixed batch route."""

    packed_output: torch.Tensor
    outputs: list[torch.Tensor]
    request_ids: list[str]
    request_sizes: list[int]
    mode: str
    slot_count: int
    group_count: int

    def output_for(self, request_id: str) -> torch.Tensor:
        try:
            index = self.request_ids.index(request_id)
        except ValueError as exc:
            raise KeyError(f"unknown request_id {request_id!r}") from exc
        return self.outputs[index]

    @property
    def outputs_by_id(self) -> dict[str, torch.Tensor]:
        return dict(zip(self.request_ids, self.outputs))


@dataclass
class _Slot:
    key: tuple[Any, ...]
    adapter: Optional[LoRAAdapter]
    scaling: float
    token_indices: list[int] = field(default_factory=list)


@dataclass
class _Plan:
    requests: list[LoRARequest]
    x: torch.Tensor
    sizes: list[int]
    leading_shapes: list[tuple[int, ...]]
    slots: list[_Slot]


def _build_plan(
    requests: Sequence[LoRARequest],
    in_features: int,
    adapters: Sequence[Optional[LoRAAdapter]],
    scales: Sequence[float],
) -> _Plan:
    parts: list[torch.Tensor] = []
    sizes: list[int] = []
    leading_shapes: list[tuple[int, ...]] = []

    for request in requests:
        x = request.input
        if x.shape[-1] != in_features:
            raise ValueError(
                f"request {request.request_id!r} feature dimension {x.shape[-1]} "
                f"!= router in_features {in_features}"
            )
        leading_shape = tuple(x.shape[:-1])
        flattened = x.reshape(-1, in_features)
        parts.append(flattened)
        sizes.append(int(flattened.shape[0]))
        leading_shapes.append(leading_shape)

    x = torch.cat(parts, dim=0) if parts else torch.empty((0, in_features))

    slots: list[_Slot] = []
    slot_index_by_key: dict[tuple[Any, ...], int] = {}
    offset = 0
    for request, adapter, scale, size in zip(requests, adapters, scales, sizes):
        if adapter is None or adapter.rank == 0:
            key = ("__passthrough__",)
            slot_adapter: Optional[LoRAAdapter] = None
            effective_scale = 0.0
        else:
            effective_scale = _finite_float(scale, "slot scaling")
            key = ("lora", id(adapter), effective_scale)
            slot_adapter = adapter

        slot_index = slot_index_by_key.get(key)
        if slot_index is None:
            slot = _Slot(
                key=key, adapter=slot_adapter, scaling=effective_scale
            )
            slot_index = len(slots)
            slots.append(slot)
            slot_index_by_key[key] = slot_index
        slots[slot_index].token_indices.extend(range(offset, offset + size))
        offset += size

    return _Plan(
        requests=list(requests),
        x=x,
        sizes=sizes,
        leading_shapes=leading_shapes,
        slots=slots,
    )


def _padded_slot_x(x: torch.Tensor, indices: Sequence[int], max_rows: int) -> torch.Tensor:
    index_tensor = torch.as_tensor(indices, dtype=torch.long, device=x.device)
    selected = x.index_select(0, index_tensor)
    missing = max_rows - selected.shape[0]
    if missing > 0:
        selected = F.pad(selected, (0, 0, 0, missing))
    return selected


def _index_tensor(indices: Sequence[int], device: torch.device) -> torch.Tensor:
    return torch.as_tensor(indices, dtype=torch.long, device=device)


def _split_outputs(
    packed_output: torch.Tensor, plan: _Plan, out_features: int
) -> list[torch.Tensor]:
    chunks = torch.split(packed_output, plan.sizes, dim=0)
    outputs: list[torch.Tensor] = []
    for chunk, leading_shape in zip(chunks, plan.leading_shapes):
        outputs.append(chunk.reshape(*leading_shape, out_features))
    return outputs


def _run_bypass(
    plan: _Plan,
    out_features: int,
    base_weight: Optional[torch.Tensor],
    base_bias: Optional[torch.Tensor],
) -> tuple[torch.Tensor, int, int]:
    x = plan.x
    total_tokens = int(x.shape[0])

    if base_weight is not None:
        packed_output = F.linear(x, base_weight, base_bias)
    else:
        packed_output = x.new_zeros((total_tokens, out_features))

    delta = x.new_zeros((total_tokens, out_features))
    rank_groups: dict[int, list[_Slot]] = {}
    for slot in plan.slots:
        if slot.adapter is not None and slot.adapter.rank > 0:
            rank_groups.setdefault(slot.adapter.rank, []).append(slot)

    for rank, slots in rank_groups.items():
        max_rows = max(len(slot.token_indices) for slot in slots)
        x_stack = torch.stack(
            [_padded_slot_x(x, slot.token_indices, max_rows) for slot in slots],
            dim=0,
        )
        a_stack = torch.stack(
            [slot.adapter.lora_A for slot in slots if slot.adapter is not None],
            dim=0,
        )
        b_stack = torch.stack(
            [slot.adapter.lora_B for slot in slots if slot.adapter is not None],
            dim=0,
        )
        if a_stack.shape[0] != len(slots) or b_stack.shape[0] != len(slots):
            raise RuntimeError("internal routing error: adapter slot count mismatch")

        hidden = torch.bmm(x_stack, a_stack.mT)
        delta_padded = torch.bmm(hidden, b_stack.mT)

        delta_pieces: list[torch.Tensor] = []
        index_pieces: list[torch.Tensor] = []
        for batch_index, slot in enumerate(slots):
            token_count = len(slot.token_indices)
            slot_delta = delta_padded[batch_index, :token_count, :]
            slot_delta = slot_delta * slot.scaling
            delta_pieces.append(slot_delta)
            index_pieces.append(_index_tensor(slot.token_indices, x.device))

        delta_all = torch.cat(delta_pieces, dim=0)
        index_all = torch.cat(index_pieces, dim=0)
        delta = torch.index_copy(delta, 0, index_all, delta_all)

    packed_output = packed_output + delta
    return packed_output, len(rank_groups), len(plan.slots)


def _run_merge(
    plan: _Plan,
    out_features: int,
    base_weight: Optional[torch.Tensor],
    base_bias: Optional[torch.Tensor],
) -> tuple[torch.Tensor, int, int]:
    x = plan.x
    total_tokens = int(x.shape[0])
    max_rows = max((len(slot.token_indices) for slot in plan.slots), default=0)

    x_stack = torch.stack(
        [_padded_slot_x(x, slot.token_indices, max_rows) for slot in plan.slots],
        dim=0,
    )

    if base_weight is None:
        zero_base = x.new_zeros((out_features, x.shape[1]))
    else:
        zero_base = None

    merged_weights: list[torch.Tensor] = []
    for slot in plan.slots:
        base = base_weight if base_weight is not None else zero_base
        assert base is not None
        if slot.adapter is None or slot.adapter.rank == 0:
            merged_weight = base
        else:
            merged_weight = base + slot.adapter.delta_weight(
                scaling=slot.scaling
            )
        merged_weights.append(merged_weight)

    weight_stack = torch.stack(merged_weights, dim=0)
    merged_padded = torch.bmm(x_stack, weight_stack.mT)

    output_pieces: list[torch.Tensor] = []
    index_pieces: list[torch.Tensor] = []
    for batch_index, slot in enumerate(plan.slots):
        token_count = len(slot.token_indices)
        output_pieces.append(merged_padded[batch_index, :token_count, :])
        index_pieces.append(_index_tensor(slot.token_indices, x.device))

    output_all = torch.cat(output_pieces, dim=0)
    index_all = torch.cat(index_pieces, dim=0)
    packed_output = x.new_zeros((total_tokens, out_features))
    packed_output = torch.index_copy(packed_output, 0, index_all, output_all)
    if base_bias is not None:
        packed_output = packed_output + base_bias

    return packed_output, 1, len(plan.slots)


def execute_route(
    plan: _Plan,
    *,
    out_features: int,
    base_weight: Optional[torch.Tensor] = None,
    base_bias: Optional[torch.Tensor] = None,
    mode: Union[RouteMode, str] = RouteMode.BYPASS,
) -> RouteResult:
    """Execute an already-built :class:`_Plan` (mainly useful for benchmarks)."""
    route_mode = RouteMode.coerce(mode)
    in_features = int(plan.x.shape[1])
    out_features = int(out_features)

    if base_weight is not None:
        _check_base_weight(base_weight, out_features, in_features)
        if base_bias is not None and tuple(base_bias.shape) != (out_features,):
            raise ValueError(
                f"base_bias shape {tuple(base_bias.shape)} != ({out_features},)"
            )
    elif base_bias is not None:
        raise ValueError("base_bias requires base_weight")

    for slot in plan.slots:
        adapter = slot.adapter
        if adapter is not None:
            if adapter.in_features != in_features or adapter.out_features != out_features:
                raise ValueError("adapter dimensions do not match router dimensions")

    if route_mode is RouteMode.BYPASS:
        packed_output, group_count, slot_count = _run_bypass(
            plan, out_features, base_weight, base_bias
        )
    else:
        packed_output, group_count, slot_count = _run_merge(
            plan, out_features, base_weight, base_bias
        )

    outputs = _split_outputs(packed_output, plan, out_features)
    return RouteResult(
        packed_output=packed_output,
        outputs=outputs,
        request_ids=[request.request_id for request in plan.requests],
        request_sizes=list(plan.sizes),
        mode=route_mode.value,
        slot_count=slot_count,
        group_count=group_count,
    )


def merge_weights(
    base_weight: torch.Tensor,
    adapter: LoRAAdapter,
    scaling: Optional[float] = None,
) -> torch.Tensor:
    """Functional safe merge: return ``base_weight + scale * B @ A``."""
    return adapter.merged_weight(base_weight, scaling)


def unmerge_weights(
    merged_weight: torch.Tensor,
    adapter: LoRAAdapter,
    scaling: Optional[float] = None,
) -> torch.Tensor:
    """Functional safe decomposition: subtract the adapter delta from merged weight."""
    _check_base_weight(merged_weight, adapter.out_features, adapter.in_features)
    return merged_weight - adapter.delta_weight(scaling)


def merge_adapter_copy(
    linear: nn.Linear,
    adapter: LoRAAdapter,
    scaling: Optional[float] = None,
) -> nn.Linear:
    """Return a new ``nn.Linear`` with the adapter merged; do not mutate ``linear``."""
    if not isinstance(linear, nn.Linear):
        raise TypeError("linear must be an nn.Linear instance")
    if linear.in_features != adapter.in_features or linear.out_features != adapter.out_features:
        raise ValueError("adapter dimensions do not match the linear layer")

    merged = nn.Linear(
        linear.in_features,
        linear.out_features,
        bias=linear.bias is not None,
        device=linear.weight.device,
        dtype=linear.weight.dtype,
    )
    with torch.no_grad():
        merged_weight = merge_weights(linear.weight, adapter, scaling)
        assert_finite_tensor(merged_weight, "merged weight")
        merged.weight.copy_(merged_weight)
        if linear.bias is not None:
            merged.bias.copy_(linear.bias)
    merged.train(linear.training)
    return merged


@dataclass
class MergeHandle:
    """Receipt for an in-place merge; call :meth:`unmerge` to reverse it."""

    linear: nn.Linear
    key: str
    delta: torch.Tensor
    scaling: float
    active: bool = True

    def unmerge(self) -> bool:
        if not self.active:
            return False
        with torch.no_grad():
            delta = self.delta.to(
                device=self.linear.weight.device, dtype=self.linear.weight.dtype
            )
            self.linear.weight.data.sub_(delta)
        self.active = False
        keys = getattr(self.linear, "_hetero_lora_merge_keys", None)
        if isinstance(keys, set):
            keys.discard(self.key)
        return True


def merge_adapter_inplace(
    linear: nn.Linear,
    adapter: LoRAAdapter,
    *,
    scaling: Optional[float] = None,
    adapter_key: Optional[str] = None,
) -> MergeHandle:
    """Merge one adapter into ``linear.weight`` and return a reversible handle.

    The adapter and its parameters are never modified.  A second active merge of
    the same adapter key into the same layer is rejected to prevent double-add.
    """
    if not isinstance(linear, nn.Linear):
        raise TypeError("linear must be an nn.Linear instance")
    if linear.in_features != adapter.in_features or linear.out_features != adapter.out_features:
        raise ValueError("adapter dimensions do not match the linear layer")

    key = str(adapter_key if adapter_key is not None else id(adapter))
    keys = getattr(linear, "_hetero_lora_merge_keys", None)
    if not isinstance(keys, set):
        keys = set()
        object.__setattr__(linear, "_hetero_lora_merge_keys", keys)
    if key in keys:
        raise RuntimeError(
            f"adapter key {key!r} is already merged into this Linear; unmerge its "
            "handle before merging again"
        )

    effective_scaling = adapter.scaling if scaling is None else _finite_float(
        scaling, "scaling"
    )
    delta = adapter.delta_weight(effective_scaling).detach().clone()
    delta = delta.to(device=linear.weight.device, dtype=linear.weight.dtype)
    assert_finite_tensor(delta, "LoRA delta")

    with torch.no_grad():
        linear.weight.data.add_(delta)
        assert_finite_tensor(linear.weight, "merged linear weight")

    handle = MergeHandle(
        linear=linear,
        key=key,
        delta=delta,
        scaling=effective_scaling,
        active=True,
    )
    keys.add(key)
    return handle


@contextmanager
def merged_adapter_context(
    linear: nn.Linear,
    adapter: LoRAAdapter,
    *,
    scaling: Optional[float] = None,
    adapter_key: Optional[str] = None,
):
    """Context manager that merges on entry and unmerges on exit."""
    handle = merge_adapter_inplace(
        linear, adapter, scaling=scaling, adapter_key=adapter_key
    )
    try:
        yield handle
    finally:
        handle.unmerge()


class HeteroLoRARouter(nn.Module):
    """Registry and batch router for heterogeneous multi-tenant LoRA adapters.

    The router owns registered adapters in an :class:`nn.ModuleList` so that
    :meth:`to`, :meth:`train`, :meth:`eval`, and optimizer collection behave like
    normal PyTorch modules.  Base-layer weights remain owned by the engine and are
    passed to :meth:`route` on every call.
    """

    def __init__(self, in_features: int, out_features: int) -> None:
        super().__init__()
        self.in_features = int(in_features)
        self.out_features = int(out_features)
        self._adapter_modules = nn.ModuleList()
        self._adapter_index: dict[str, int] = {}
        self._adapter_tenant: dict[str, str] = {}
        self._tenant_adapter_ids: dict[str, set[str]] = {}

    @property
    def adapter_ids(self) -> list[str]:
        return list(self._adapter_index.keys())

    @property
    def adapters(self) -> dict[str, LoRAAdapter]:
        return {
            adapter_id: self._adapter_modules[index]
            for adapter_id, index in self._adapter_index.items()
        }

    @property
    def tenant_ids(self) -> list[str]:
        return sorted(self._tenant_adapter_ids.keys())

    def register_adapter(
        self,
        adapter_id: str,
        adapter: Optional[LoRAAdapter] = None,
        *,
        tenant_id: Optional[str] = None,
        rank: Optional[int] = None,
        scaling: float = 1.0,
        replace: bool = False,
        **adapter_kwargs: Any,
    ) -> LoRAAdapter:
        """Register an existing adapter or construct one from rank/scaling."""
        adapter_id = str(adapter_id)
        if adapter_id in self._adapter_index and not replace:
            raise ValueError(f"adapter_id {adapter_id!r} is already registered")

        if adapter is None:
            if rank is None:
                raise ValueError("either adapter or rank must be provided")
            adapter = LoRAAdapter(
                self.in_features,
                self.out_features,
                rank,
                scaling=scaling,
                **adapter_kwargs,
            )
        if not isinstance(adapter, LoRAAdapter):
            raise TypeError("registered adapter must be a LoRAAdapter")
        if adapter.in_features != self.in_features or adapter.out_features != self.out_features:
            raise ValueError(
                f"adapter {adapter_id!r} dimensions "
                f"({adapter.out_features},{adapter.in_features}) do not match router "
                f"({self.out_features},{self.in_features})"
            )

        if adapter_id in self._adapter_index:
            index = self._adapter_index[adapter_id]
            self._adapter_modules[index] = adapter
        else:
            self._adapter_index[adapter_id] = len(self._adapter_modules)
            self._adapter_modules.append(adapter)

        if tenant_id is not None:
            tenant_id = str(tenant_id)
            self._adapter_tenant[adapter_id] = tenant_id
            self._tenant_adapter_ids.setdefault(tenant_id, set()).add(adapter_id)
        return adapter

    def register_tenant_adapter(
        self,
        tenant_id: str,
        adapter_id: str,
        adapter: Optional[LoRAAdapter] = None,
        *,
        rank: Optional[int] = None,
        scaling: float = 1.0,
        replace: bool = False,
        **adapter_kwargs: Any,
    ) -> LoRAAdapter:
        """Register an adapter and explicitly bind it to a tenant."""
        return self.register_adapter(
            adapter_id,
            adapter,
            tenant_id=tenant_id,
            rank=rank,
            scaling=scaling,
            replace=replace,
            **adapter_kwargs,
        )

    def get_adapter(self, adapter_id: str) -> LoRAAdapter:
        adapter_id = str(adapter_id)
        try:
            return self._adapter_modules[self._adapter_index[adapter_id]]
        except KeyError as exc:
            raise KeyError(
                f"unknown adapter_id {adapter_id!r}; registered: {self.adapter_ids}"
            ) from exc

    def tenant_adapter_ids(self, tenant_id: str) -> list[str]:
        return sorted(self._tenant_adapter_ids.get(str(tenant_id), set()))

    def tenant_parameters(self, tenant_id: str) -> Iterator[nn.Parameter]:
        """Yield only parameters owned by one tenant's registered adapters."""
        for adapter_id in self.tenant_adapter_ids(tenant_id):
            yield from self.get_adapter(adapter_id).parameters()

    def tenant_named_parameters(
        self, tenant_id: str
    ) -> Iterator[tuple[str, nn.Parameter]]:
        for adapter_id in self.tenant_adapter_ids(tenant_id):
            for name, parameter in self.get_adapter(adapter_id).named_parameters():
                yield f"{adapter_id}.{name}", parameter

    def tenant_state_dict(self, tenant_id: str) -> dict[str, dict[str, torch.Tensor]]:
        return {
            adapter_id: self.get_adapter(adapter_id).state_dict()
            for adapter_id in self.tenant_adapter_ids(tenant_id)
        }

    def load_tenant_state_dict(
        self, tenant_id: str, state_dict: Mapping[str, dict[str, torch.Tensor]]
    ) -> None:
        for adapter_id, adapter_state in state_dict.items():
            self.get_adapter(adapter_id).load_state_dict(adapter_state)

    def build_tenant_optimizers(
        self,
        optimizer_cls: type[torch.optim.Optimizer] = torch.optim.AdamW,
        *,
        lr: float = 1e-3,
        **optimizer_kwargs: Any,
    ) -> dict[str, torch.optim.Optimizer]:
        """Create one independent optimizer per tenant for isolated updates."""
        return {
            tenant_id: optimizer_cls(
                list(self.tenant_parameters(tenant_id)), lr=lr, **optimizer_kwargs
            )
            for tenant_id in self.tenant_ids
        }

    def _resolve_adapter(self, request: LoRARequest) -> Optional[LoRAAdapter]:
        if request.adapter is not None:
            return request.adapter
        if request.adapter_id is None:
            return None
        return self.get_adapter(request.adapter_id)

    def route(
        self,
        requests: Union[LoRARequest, Sequence[LoRARequest]],
        *,
        base_weight: Optional[torch.Tensor] = None,
        base_bias: Optional[torch.Tensor] = None,
        mode: Union[RouteMode, str] = RouteMode.BYPASS,
    ) -> RouteResult:
        """Route an arbitrary-order mixed request batch.

        Outputs in ``RouteResult.outputs`` are aligned with the supplied request
        sequence.  ``packed_output`` concatenates every request's flattened token
        rows in that same order.
        """
        route_mode = RouteMode.coerce(mode)
        if isinstance(requests, LoRARequest):
            request_list = [requests]
        else:
            request_list = list(requests)

        if not request_list:
            dtype = base_weight.dtype if base_weight is not None else torch.get_default_dtype()
            device = base_weight.device if base_weight is not None else torch.device("cpu")
            return RouteResult(
                packed_output=torch.empty((0, self.out_features), dtype=dtype, device=device),
                outputs=[],
                request_ids=[],
                request_sizes=[],
                mode=route_mode.value,
                slot_count=0,
                group_count=0,
            )

        adapters: list[Optional[LoRAAdapter]] = []
        scales: list[float] = []
        for request in request_list:
            if not isinstance(request, LoRARequest):
                raise TypeError("route requests must be LoRARequest instances")
            adapter = self._resolve_adapter(request)
            adapters.append(adapter)
            if request.scaling is not None:
                scale = request.scaling
            elif adapter is not None:
                scale = adapter.scaling
            else:
                scale = 1.0
            scales.append(scale)

        plan = _build_plan(
            request_list, self.in_features, adapters, scales
        )
        return execute_route(
            plan,
            out_features=self.out_features,
            base_weight=base_weight,
            base_bias=base_bias,
            mode=route_mode,
        )

    def forward(
        self,
        requests: Union[LoRARequest, Sequence[LoRARequest]],
        *,
        base_weight: Optional[torch.Tensor] = None,
        base_bias: Optional[torch.Tensor] = None,
        mode: Union[RouteMode, str] = RouteMode.BYPASS,
    ) -> RouteResult:
        return self.route(
            requests,
            base_weight=base_weight,
            base_bias=base_bias,
            mode=mode,
        )


MultiTenantLoRARouter = HeteroLoRARouter
LoRARouter = HeteroLoRARouter
MultiTenantLoRABatchRouter = HeteroLoRARouter
HeterogeneousLoRARouter = HeteroLoRARouter
LoRABatchRouter = HeteroLoRARouter
MultiLoRARouter = HeteroLoRARouter


class MultiLoRALinear(nn.Module):
    """Drop-in style linear layer with a shared base and a mixed LoRA router."""

    def __init__(
        self,
        in_features: int,
        out_features: int,
        bias: bool = True,
        *,
        router: Optional[HeteroLoRARouter] = None,
        device: Optional[torch.device] = None,
        dtype: Optional[torch.dtype] = None,
    ) -> None:
        super().__init__()
        self.in_features = int(in_features)
        self.out_features = int(out_features)
        self.base = nn.Linear(
            in_features, out_features, bias=bias, device=device, dtype=dtype
        )
        self.router = router or HeteroLoRARouter(in_features, out_features)
        if self.router.in_features != in_features or self.router.out_features != out_features:
            raise ValueError("provided router dimensions do not match MultiLoRALinear")

    def register_adapter(
        self,
        adapter_id: str,
        adapter: Optional[LoRAAdapter] = None,
        *,
        tenant_id: Optional[str] = None,
        rank: Optional[int] = None,
        scaling: float = 1.0,
        replace: bool = False,
        **adapter_kwargs: Any,
    ) -> LoRAAdapter:
        return self.router.register_adapter(
            adapter_id,
            adapter,
            tenant_id=tenant_id,
            rank=rank,
            scaling=scaling,
            replace=replace,
            **adapter_kwargs,
        )

    def route(
        self,
        requests: Union[LoRARequest, Sequence[LoRARequest]],
        mode: Union[RouteMode, str] = RouteMode.BYPASS,
    ) -> RouteResult:
        return self.router.route(
            requests,
            base_weight=self.base.weight,
            base_bias=self.base.bias,
            mode=mode,
        )

    def forward(
        self,
        requests: Union[LoRARequest, Sequence[LoRARequest]],
        mode: Union[RouteMode, str] = RouteMode.BYPASS,
    ) -> RouteResult:
        return self.route(requests, mode=mode)

    def merge_adapter_copy(
        self, adapter_id: str, scaling: Optional[float] = None
    ) -> nn.Linear:
        return merge_adapter_copy(
            self.base, self.router.get_adapter(adapter_id), scaling
        )

    def merge_adapter_inplace(
        self,
        adapter_id: str,
        *,
        scaling: Optional[float] = None,
    ) -> MergeHandle:
        return merge_adapter_inplace(
            self.base,
            self.router.get_adapter(adapter_id),
            scaling=scaling,
            adapter_key=adapter_id,
        )

    @contextmanager
    def merged_adapter(
        self, adapter_id: str, scaling: Optional[float] = None
    ):
        handle = self.merge_adapter_inplace(adapter_id, scaling=scaling)
        try:
            yield handle
        finally:
            handle.unmerge()


HeteroLoRALinear = MultiLoRALinear


def route_lora_batch(
    requests: Sequence[LoRARequest],
    *,
    in_features: int,
    out_features: int,
    base_weight: Optional[torch.Tensor] = None,
    base_bias: Optional[torch.Tensor] = None,
    mode: Union[RouteMode, str] = RouteMode.BYPASS,
) -> RouteResult:
    """Functional entry point for engines that keep their own adapter registry."""
    router = HeteroLoRARouter(in_features, out_features)
    direct_requests: list[LoRARequest] = []
    for request in requests:
        if request.adapter is None and request.adapter_id is not None:
            raise ValueError(
                "route_lora_batch only accepts direct LoRARequest.adapter; "
                "use HeteroLoRARouter for adapter_id resolution"
            )
        direct_requests.append(request)
    return router.route(
        direct_requests,
        base_weight=base_weight,
        base_bias=base_bias,
        mode=mode,
    )
