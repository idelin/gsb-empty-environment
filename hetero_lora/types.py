"""Data structures for heterogeneous multi-adapter batch alignment."""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Optional, Sequence, Tuple, Union

import numpy as np

ArrayLike = Union[np.ndarray, Sequence[Any]]
FeatureShards = Optional[Sequence[np.ndarray]]


@dataclass(frozen=True)
class LoRAAdapter:
    """A low-rank adapter bound to one base projection.

    The LoRA delta for a request with activation ``x`` of shape
    ``(tokens, in_features)`` is::

        delta = scale * (x @ lora_A.T) @ lora_B.T

    with ``lora_A`` shaped ``(rank, in_features)`` (the down projection) and
    ``lora_B`` shaped ``(out_features, rank)`` (the up projection).

    A rank of zero (``lora_A`` with shape ``(0, in_features)`` and
    ``lora_B`` with shape ``(out_features, 0)``) is accepted and treated as
    a pure base-model passthrough, exactly like ``adapter=None``.
    """

    lora_A: np.ndarray
    lora_B: np.ndarray
    scale: float = 1.0
    adapter_id: Optional[str] = None

    def __post_init__(self) -> None:
        matrix_a = np.asarray(self.lora_A)
        matrix_b = np.asarray(self.lora_B)
        if matrix_a.ndim != 2 or matrix_b.ndim != 2:
            raise ValueError(
                "LoRAAdapter expects 2-D lora_A/lora_B, got shapes "
                f"{matrix_a.shape} and {matrix_b.shape}"
            )
        rank = int(matrix_a.shape[0])
        if matrix_b.shape[1] != rank:
            raise ValueError(
                "LoRA rank mismatch: lora_A has rank "
                f"{rank} but lora_B has inner dimension {matrix_b.shape[1]}"
            )
        if not np.isscalar(self.scale) or not np.isfinite(float(self.scale)):
            raise ValueError(f"LoRAAdapter.scale must be a finite scalar, got {self.scale!r}")
        object.__setattr__(self, "lora_A", matrix_a)
        object.__setattr__(self, "lora_B", matrix_b)
        object.__setattr__(self, "scale", float(self.scale))

    @property
    def rank(self) -> int:
        return int(self.lora_A.shape[0])

    @property
    def in_features(self) -> int:
        return int(self.lora_A.shape[1])

    @property
    def out_features(self) -> int:
        return int(self.lora_B.shape[0])

    @property
    def key(self) -> str:
        """Stable grouping key.

        Explicit ``adapter_id`` wins; otherwise the object identity is used so
        that the same registered adapter shared by several requests is grouped
        while distinct adapters (even with identical rank) never share weights.
        """
        if self.adapter_id is not None:
            return f"id:{self.adapter_id}"
        return f"obj:{id(self)}"

    @property
    def is_passthrough(self) -> bool:
        return self.rank == 0


@dataclass
class BatchRequest:
    """One request in a mixed adapter batch.

    Parameters
    ----------
    hidden_states:
        Activation tensor ``(tokens, in_features)``.  It may be padded to
        ``length`` valid tokens (see ``length``).
    adapter:
        Bound adapter, or ``None`` for a base-model-only request (rank 0).
    scale:
        Per-request scaling coefficient.  When ``None`` the adapter's own
        default scale is used.  The scale is always routed together with this
    request's slot and is never inherited from a neighbouring request.
    request_id:
        Opaque correlation identifier returned in :class:`BatchResult`.
    slot:
        Explicit compute slot in the packed batch.  When ``None`` the request
        position in the request sequence is used as the slot.  Slots must be a
        permutation of ``0..n_requests-1`` within one batch.
    length:
        Number of valid token rows when ``hidden_states`` is padded.  Defaults
        to the full first dimension.
    feature_shards:
        Optional simulated feature-split layout: a sequence of tensors
        ``(tokens, feature_shard_width)`` partitioning the input feature
        dimension contiguously.  When provided the engine reduces the shard
        partials instead of splitting ``hidden_states`` itself.
    """

    hidden_states: ArrayLike
    adapter: Optional[LoRAAdapter] = None
    scale: Optional[float] = None
    request_id: Any = None
    slot: Optional[int] = None
    length: Optional[int] = None
    feature_shards: Optional[Sequence[np.ndarray]] = None

    def __post_init__(self) -> None:
        if self.request_id is None:
            self.request_id = id(self)
        if self.scale is not None:
            self.scale = float(self.scale)
        if self.slot is not None:
            self.slot = int(self.slot)
        if self.length is not None:
            self.length = int(self.length)
        if self.feature_shards is not None:
            self.feature_shards = tuple(np.asarray(shard) for shard in self.feature_shards)

    def effective_scale(self) -> float:
        if self.scale is not None:
            return self.scale
        if self.adapter is not None:
            return self.adapter.scale
        return 0.0


@dataclass(frozen=True)
class RouteEntry:
    """Routing record for one logical request."""

    request_index: int
    request_id: Any
    slot: int
    length: int
    adapter_key: Optional[str]
    adapter_id: Optional[str]
    rank: int
    scale: float
    passthrough: bool


@dataclass(frozen=True)
class RankGroupPlan:
    """Execution plan for one adapter group (one adapter identity)."""

    adapter_key: str
    adapter_id: Optional[str]
    rank: int
    slots: Tuple[int, ...]
    request_indices: Tuple[int, ...]
    token_lengths: Tuple[int, ...]
    packed_tokens: int
    packed_h_shape: Tuple[int, int]
    packed_delta_shape: Tuple[int, int]

    @property
    def rank_activation_bytes(self) -> int:
        """Bytes of the exact-rank packed down-projection intermediate."""
        return int(self.packed_h_shape[0] * self.packed_h_shape[1]) * np.dtype(np.float64).itemsize


@dataclass
class RoutingPlan:
    """Full slot routing / grouping plan for one batch."""

    num_requests: int
    num_slots: int
    slot_to_request: Tuple[int, ...]
    routes: Tuple[RouteEntry, ...]
    groups: Tuple[RankGroupPlan, ...]
    total_tokens: int
    feature_partition: Tuple[Tuple[int, int], ...]

    def route_for_request(self, request_index: int) -> RouteEntry:
        return self.routes[request_index]

    def route_for_slot(self, slot: int) -> RouteEntry:
        return self.routes[self.slot_to_request[slot]]

    def exact_rank_intermediate_elements(self) -> int:
        """Total elements of packed exact-rank ``H`` buffers."""
        return sum(group.packed_h_shape[0] * group.packed_h_shape[1] for group in self.groups)

    def padded_max_rank_intermediate_elements(self, max_rank: int) -> int:
        """Elements a naive implementation would allocate by padding every
        request's rank dimension up to ``max_rank`` (per-token layout)."""
        return self.total_tokens * int(max_rank)

    def memory_saving_ratio(self, max_rank: Optional[int] = None) -> float:
        """``1 - exact / padded`` for the rank intermediates."""
        if max_rank is None:
            max_rank = max((group.rank for group in self.groups), default=0)
        padded = self.padded_max_rank_intermediate_elements(max_rank)
        if padded == 0:
            return 0.0
        return 1.0 - self.exact_rank_intermediate_elements() / padded


@dataclass
class BatchResult:
    """Outputs of :meth:`HeteroLoRABatchEngine.forward`."""

    outputs: list  # type: ignore[type-arg]
    outputs_by_slot: list  # type: ignore[type-arg]
    request_ids: Tuple[Any, ...]
    routing: RoutingPlan
    dtype: Any = None
    backend: str = "numpy"

    def __iter__(self):
        return iter(self.outputs)

    def __len__(self) -> int:
        return len(self.outputs)

    def as_list(self) -> list:
        return list(self.outputs)
