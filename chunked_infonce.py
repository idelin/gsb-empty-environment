"""Chunked InfoNCE contrastive loss with global-index masking and RemoteGrad routing.

This module implements a memory-bounded, numerically exact chunked InfoNCE
objective for a scheduler that spans many worker replicas.  The global
similarity matrix is never materialized: the block grid walks
``query_block x key_block`` pairs where each block is at most one replica
shard (or a user supplied ``chunk_size`` sub-block), so the peak live
similarity block is ``O(local_shard^2)``.

The chunked forward uses an online stable log-sum-exp accumulator; the
autograd backward recomputes each block and routes ``dL/dZ`` contributions
back to the owning shard slot.  A custom :class:`torch.autograd.Function`
is the boundary so PyTorch never retains every block logits for backward
(which would aggregate to the full ``N x N`` matrix).

Public API
----------
* :class:`LogitScale` - learnable temperature as ``scale = exp(log_scale)``.
* :class:`FalseNegativeMask` - global-index aware self-diagonal and
  same-source false-negative exclusion, evaluated block-wise.
* :class:`RemoteGrad` - handle for a remote replica shard and its gradient
  route (transparent tensor provider; ``.grad`` is populated by
  ``loss.backward()`` and explicit route payloads are also supported).
* :class:`ChunkedInfoNCE` - one-directional chunked InfoNCE module.
* :class:`SymmetricContrastive` - bidirectional symmetric
  (image<->text style) contrastive module.
* :func:`chunked_info_nce` - functional entry point.
* :func:`chunked_infonce_remote_routes` - graph-free explicit RemoteGrad
  payload routing for out-of-process replicas.

Only CPU PyTorch and the Python standard library are required.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field
from typing import Any, Callable, Optional, Sequence, Union

import torch
import torch.nn as nn
import torch.nn.functional as F

__all__ = [
    "LogitScale",
    "FalseNegativeMask",
    "RemoteGrad",
    "RemoteGradient",
    "RemoteGradRouter",
    "ChunkedInfoNCE",
    "ChunkedInfoNCELoss",
    "InfoNCE",
    "SymmetricContrastive",
    "SymmetricInfoNCE",
    "ChunkedInfoNCEPlan",
    "chunked_info_nce",
    "chunked_infonce",
    "info_nce_loss",
    "symmetric_contrastive",
    "chunked_infonce_remote_routes",
]


ShardLike = Union[torch.Tensor, "RemoteGrad"]
ScaleLike = Union["LogitScale", nn.Module, torch.Tensor, float, int, None]
MaskLike = Union["FalseNegativeMask", torch.Tensor, Callable[..., torch.Tensor], None]


# ---------------------------------------------------------------------------
# Learnable temperature scale
# ---------------------------------------------------------------------------


class LogitScale(nn.Module):
    """Learnable logit multiplier ``scale = exp(log_scale)``.

    InfoNCE logits are ``scale * cosine_similarity`` (equivalently
    ``cosine / temperature`` with ``temperature = 1 / scale``).  The
    parameterization mirrors the common CLIP-style ``logit_scale`` so the
    temperature gradient matches a dense single-batch baseline that uses the
    same holder.

    ``min_scale`` / ``max_scale`` optionally clamp the *used* multiplier.
    Clamping is differentiable (zero gradient outside the range) and is off
    by default so extreme boundary values follow the raw exponential math.
    """

    def __init__(
        self,
        init_scale: float = 1.0,
        *,
        init_temperature: Optional[float] = None,
        temperature: Optional[float] = None,
        tau: Optional[float] = None,
        init_log_scale: Optional[float] = None,
        min_scale: Optional[float] = None,
        max_scale: Optional[float] = None,
        learnable: bool = True,
        dtype: Optional[torch.dtype] = None,
    ) -> None:
        super().__init__()
        if init_log_scale is not None:
            value = float(init_log_scale)
        else:
            temperature_value = (
                init_temperature
                if init_temperature is not None
                else (temperature if temperature is not None else tau)
            )
            if temperature_value is not None:
                if float(temperature_value) <= 0.0:
                    raise ValueError("temperature must be positive")
                value = -math.log(float(temperature_value))
            else:
                if float(init_scale) <= 0.0:
                    raise ValueError("init_scale must be positive")
                value = math.log(float(init_scale))
        param_dtype = dtype if dtype is not None else torch.get_default_dtype()
        self.log_scale = nn.Parameter(
            torch.tensor(value, dtype=param_dtype), requires_grad=bool(learnable)
        )
        self.min_scale = None if min_scale is None else float(min_scale)
        self.max_scale = None if max_scale is None else float(max_scale)
        if self.min_scale is not None and self.max_scale is not None:
            if self.min_scale > self.max_scale:
                raise ValueError("min_scale must be <= max_scale")

    def forward(self) -> torch.Tensor:
        scale = torch.exp(self.log_scale)
        if self.min_scale is not None:
            scale = scale.clamp_min(self.min_scale)
        if self.max_scale is not None:
            scale = scale.clamp_max(self.max_scale)
        return scale

    @property
    def scale(self) -> torch.Tensor:
        return self.forward()

    @torch.no_grad()
    def set_scale_(self, scale: float) -> "LogitScale":
        self.log_scale.fill_(math.log(float(scale)))
        return self

    def extra_repr(self) -> str:
        return (
            f"init_log_scale={float(self.log_scale.item()):.6g}, "
            f"min_scale={self.min_scale}, max_scale={self.max_scale}, "
            f"learnable={self.log_scale.requires_grad}"
        )


# ---------------------------------------------------------------------------
# Same-source false-negative mask (block-wise, global indices)
# ---------------------------------------------------------------------------


def _encode_labels(labels: Any) -> Optional[torch.Tensor]:
    """Encode hashable labels to shared-free int64 codes; ``None`` -> -1."""
    if labels is None:
        return None
    if isinstance(labels, torch.Tensor):
        if labels.dtype.is_floating_point:
            labels = labels.detach().cpu().tolist()
        else:
            return labels.detach().cpu().long().reshape(-1)
    if isinstance(labels, (str, bytes)):
        labels = [labels]
    mapping: dict[Any, int] = {}
    codes: list[int] = []
    for label in labels:
        if label is None:
            codes.append(-1)
            continue
        if label not in mapping:
            mapping[label] = len(mapping)
        codes.append(mapping[label])
    return torch.tensor(codes, dtype=torch.long)


def _encode_pair(
    query_source: Any, key_source: Any
) -> tuple[Optional[torch.Tensor], Optional[torch.Tensor]]:
    """Encode both sides with one shared label vocabulary."""
    if query_source is None and key_source is None:
        return None, None
    if isinstance(query_source, torch.Tensor) and query_source.dtype in (
        torch.int8,
        torch.int16,
        torch.int32,
        torch.int64,
        torch.uint8,
    ) and (key_source is None or (
        isinstance(key_source, torch.Tensor)
        and key_source.dtype in (torch.int8, torch.int16, torch.int32, torch.int64, torch.uint8)
    )):
        q = query_source.detach().cpu().long().reshape(-1)
        k = None if key_source is None else key_source.detach().cpu().long().reshape(-1)
        return q, k
    def as_label_list(values: Any) -> list[Any]:
        if values is None:
            return []
        if isinstance(values, torch.Tensor):
            return values.detach().cpu().tolist()
        if isinstance(values, (str, bytes)):
            return [values]
        return list(values)

    q_labels = as_label_list(query_source)
    k_labels = as_label_list(key_source)
    if query_source is None:
        q_labels = [None] * len(k_labels)
    if key_source is None:
        k_labels = [None] * len(q_labels)
    mapping: dict[Any, int] = {}

    def encode(values: Sequence[Any]) -> torch.Tensor:
        codes: list[int] = []
        for label in values:
            if label is None:
                codes.append(-1)
                continue
            if label not in mapping:
                mapping[label] = len(mapping)
            codes.append(mapping[label])
        return torch.tensor(codes, dtype=torch.long)

    return encode(q_labels), encode(k_labels)


class FalseNegativeMask:
    """Global-index aware exclusion mask evaluated one block at a time.

    The mask never materializes the full ``A x B`` boolean matrix.  For a
    block of query ordinals ``q_rows`` and key ordinals ``k_rows`` it returns
    a ``[len(q_rows), len(k_rows)]`` boolean tensor where ``True`` marks a
    pair excluded from the InfoNCE denominator.

    Rules
    -----
    * ``self_diagonal=True`` excludes ``(ordinal == ordinal)``.  Ordinals are
      global positions in the scheduled concatenation, so uneven shard sizes
      and empty replicas never shift the diagonal.
    * Same-source filtering excludes pairs whose source codes agree.  The
      engine always re-allows the designated positive column per anchor, so
      the true aligned positive is never filtered as a false negative.

    Source ids may be integer tensors or arbitrary hashable labels; both sides
    share one vocabulary.
    """

    def __init__(
        self,
        query_source: Any = None,
        key_source: Any = None,
        *,
        source_ids: Any = None,
        key_source_ids: Any = None,
        self_diagonal: bool = False,
        same_source: bool = True,
        query_codes: Optional[torch.Tensor] = None,
        key_codes: Optional[torch.Tensor] = None,
    ) -> None:
        if query_codes is not None or key_codes is not None:
            self.query_codes = (
                None if query_codes is None else query_codes.detach().cpu().long().reshape(-1)
            )
            self.key_codes = (
                None if key_codes is None else key_codes.detach().cpu().long().reshape(-1)
            )
        else:
            q_src = query_source if query_source is not None else source_ids
            k_src = key_source if key_source is not None else key_source_ids
            self.query_codes, self.key_codes = _encode_pair(q_src, k_src)
        self.self_diagonal = bool(self_diagonal)
        self.same_source = bool(same_source)

    @classmethod
    def from_shards(
        cls,
        query_shards: Sequence[ShardLike],
        key_shards: Optional[Sequence[ShardLike]] = None,
        *,
        self_diagonal: Optional[bool] = None,
        same_source: bool = True,
    ) -> "FalseNegativeMask":
        """Build a mask from ``RemoteGrad.source_ids`` carried by shards."""
        key_shards = query_shards if key_shards is None else key_shards

        def collect(shards: Sequence[ShardLike]) -> list[Any]:
            labels: list[Any] = []
            for shard in shards:
                source = getattr(shard, "source_ids", None)
                if source is None:
                    labels.extend([None] * shard.tensor.shape[0] if hasattr(shard, "tensor") else
                                  [None] * shard.shape[0])
                else:
                    labels.extend(list(source))
            return labels

        if self_diagonal is None:
            self_diagonal = key_shards is query_shards
        return cls(
            collect(query_shards),
            collect(key_shards),
            self_diagonal=self_diagonal,
            same_source=same_source,
        )

    def swapped(self) -> "FalseNegativeMask":
        """Return the mask for the reverse direction (q<->k sources)."""
        return FalseNegativeMask(
            query_codes=self.key_codes,
            key_codes=self.query_codes,
            self_diagonal=self.self_diagonal,
            same_source=self.same_source,
        )

    def block_exclude(
        self,
        q_rows: torch.Tensor,
        k_rows: torch.Tensor,
        *,
        self_diagonal: Optional[bool] = None,
        device: Optional[torch.device] = None,
    ) -> torch.Tensor:
        q_rows = q_rows.reshape(-1)
        k_rows = k_rows.reshape(-1)
        dev = q_rows.device if device is None else device
        qc, kc = q_rows.numel(), k_rows.numel()
        exclude = torch.zeros((qc, kc), dtype=torch.bool, device=dev)
        use_self = self.self_diagonal if self_diagonal is None else self_diagonal
        if use_self:
            exclude |= q_rows[:, None].to(dev) == k_rows[None, :].to(dev)
        if self.same_source and self.query_codes is not None and self.key_codes is not None:
            q_codes = self.query_codes.to(dev)[q_rows]
            k_codes = self.key_codes.to(dev)[k_rows]
            same = q_codes[:, None] == k_codes[None, :]
            valid = (q_codes[:, None] >= 0) & (k_codes[None, :] >= 0)
            exclude |= same & valid
        return exclude

    def __call__(self, q_rows: torch.Tensor, k_rows: torch.Tensor) -> torch.Tensor:
        return self.block_exclude(q_rows, k_rows)


# ---------------------------------------------------------------------------
# Remote gradient routing handles
# ---------------------------------------------------------------------------


@dataclass
class RemoteGradient:
    """Gradient payload routed to one remote replica.

    ``grad`` is the gradient with respect to that replica's *normalized*
    embedding shard (the same tensor the chunked engine compared).  The
    owning replica applies its local L2-normalization backward before
    backpropagating into its encoder.
    """

    replica_id: Any
    name: str
    offset: int
    grad: torch.Tensor

    def to(self, device: torch.device) -> "RemoteGradient":
        return RemoteGradient(
            replica_id=self.replica_id,
            name=self.name,
            offset=self.offset,
            grad=self.grad.to(device),
        )


class RemoteGrad:
    """Handle for one worker replica's embedding shard and gradient route.

    The chunked engine transparently unwraps :attr:`tensor`.  In a single
    process, ordinary ``loss.backward()`` accumulates the exact shard gradient
    into ``tensor.grad`` (the custom chunked Function returns per-slot
    gradients and autograd routes them here).

    For real multi-process scheduling, use
    :func:`chunked_infonce_remote_routes` to obtain :class:`RemoteGradient`
    payloads, ship them to the owning replica, and call :meth:`receive`
    (or apply the normalization backward on the replica).
    """

    def __init__(
        self,
        tensor: torch.Tensor,
        *,
        replica_id: Any = None,
        name: Optional[str] = None,
        offset: int = 0,
        source_ids: Any = None,
    ) -> None:
        if not isinstance(tensor, torch.Tensor):
            raise TypeError("RemoteGrad expects a torch.Tensor embedding shard")
        if tensor.ndim != 2:
            raise ValueError(f"RemoteGrad tensor must be 2D [rows, D], got {tuple(tensor.shape)}")
        self.tensor = tensor
        self.replica_id = id(self) if replica_id is None else replica_id
        self.name = name or f"replica-{self.replica_id}"
        self.offset = int(offset)
        self.source_ids = source_ids
        self._route_grad: Optional[torch.Tensor] = None

    @property
    def shape(self) -> torch.Size:
        return self.tensor.shape

    @property
    def dtype(self) -> torch.dtype:
        return self.tensor.dtype

    @property
    def device(self) -> torch.device:
        return self.tensor.device

    @property
    def grad(self) -> Optional[torch.Tensor]:
        if self.tensor.grad is not None:
            return self.tensor.grad
        return self._route_grad

    def route(self, grad: torch.Tensor) -> None:
        """Accumulate a normalized-space gradient block/payload."""
        grad = grad.detach()
        if self._route_grad is None:
            self._route_grad = torch.zeros_like(self.tensor)
        self._route_grad.add_(grad.to(self._route_grad.dtype))

    def deliver(self, grad: torch.Tensor) -> None:
        """Alias of :meth:`route` for scheduler-side gradient delivery."""
        self.route(grad)

    def receive(self, gradient: RemoteGradient | torch.Tensor) -> None:
        if isinstance(gradient, RemoteGradient):
            if gradient.replica_id != self.replica_id:
                raise ValueError(
                    f"route belongs to replica {gradient.replica_id!r}, "
                    f"handle is {self.replica_id!r}"
                )
            self.route(gradient.grad)
        else:
            self.route(gradient)

    def zero_grad(self, set_to_none: bool = True) -> None:
        self._route_grad = None
        if self.tensor.grad is not None:
            if set_to_none:
                self.tensor.grad = None
            else:
                self.tensor.grad.zero_()

    def __repr__(self) -> str:
        return (
            f"RemoteGrad(name={self.name!r}, replica_id={self.replica_id!r}, "
            f"offset={self.offset}, shape={tuple(self.tensor.shape)})"
        )


class RemoteGradRouter:
    """Accumulates per-slot chunk gradients and emits :class:`RemoteGradient`."""

    def __init__(self, handles: Sequence[Optional[RemoteGrad]]) -> None:
        self.handles = list(handles)
        self._grads: dict[int, torch.Tensor] = {}

    def accumulate_slot(self, slot: int, grad: torch.Tensor) -> None:
        if slot not in self._grads:
            self._grads[slot] = torch.zeros_like(grad)
        self._grads[slot].add_(grad)

    def routes(self) -> list[RemoteGradient]:
        out: list[RemoteGradient] = []
        for slot, grad in self._grads.items():
            handle = self.handles[slot] if slot < len(self.handles) else None
            if handle is None:
                continue
            out.append(
                RemoteGradient(
                    replica_id=handle.replica_id,
                    name=handle.name,
                    offset=handle.offset,
                    grad=grad,
                )
            )
        return out


# ---------------------------------------------------------------------------
# Plan / block decomposition
# ---------------------------------------------------------------------------


@dataclass
class _Block:
    slot: int
    shard_index: int
    local_start: int
    local_end: int
    ord_start: int
    ord_end: int


@dataclass
class _SidePlan:
    blocks: list[_Block]
    size: int
    shard_sizes: list[int]
    slot_of_shard: list[int]
    handles: list[Optional[RemoteGrad]]


@dataclass
class ChunkedInfoNCEPlan:
    """Resolved global block plan (also returned via ``return_debug=True``)."""

    query: _SidePlan
    key: _SidePlan
    pos: torch.Tensor
    self_diagonal: bool
    reduction: str
    eps: float
    chunk_size: Optional[int]
    peak_block_elements: int = 0
    slot_owners: list[Optional[RemoteGrad]] = field(default_factory=list)


def _unwrap_shard(shard: ShardLike) -> tuple[torch.Tensor, Optional[RemoteGrad], Any]:
    if isinstance(shard, RemoteGrad):
        return shard.tensor, shard, shard.source_ids
    if isinstance(shard, torch.Tensor):
        return shard, None, None
    raise TypeError(
        "each shard must be a torch.Tensor or RemoteGrad; "
        f"got {type(shard).__name__}"
    )


def _normalize_shard(tensor: torch.Tensor, eps: float) -> torch.Tensor:
    if tensor.ndim != 2:
        raise ValueError(f"embedding shard must be 2D [rows, D], got {tuple(tensor.shape)}")
    return F.normalize(tensor, p=2, dim=-1, eps=eps)


def _build_side(
    shards: Sequence[ShardLike],
    *,
    chunk_size: Optional[int],
    eps: float,
    normalize: bool,
    device: torch.device,
    dtype: torch.dtype,
    slot_map: dict[int, int],
    slot_z: list[torch.Tensor],
    slot_owners: list[Optional[RemoteGrad]],
) -> _SidePlan:
    blocks: list[_Block] = []
    shard_sizes: list[int] = []
    slot_of_shard: list[int] = []
    handles: list[Optional[RemoteGrad]] = []
    ord_offset = 0

    for shard_index, shard in enumerate(shards):
        raw, remote, _per_shard_source = _unwrap_shard(shard)
        if raw.device != device:
            raise ValueError("all shards must live on the same device")
        rows, dim = raw.shape
        if dim <= 0:
            raise ValueError("embedding dimension must be positive")
        shard_sizes.append(int(rows))
        handles.append(remote)

        key = id(raw)
        if key not in slot_map:
            source = raw.to(dtype) if raw.dtype != dtype else raw
            z = _normalize_shard(source, eps) if normalize else source
            slot_map[key] = len(slot_z)
            slot_z.append(z)
            slot_owners.append(remote)
        slot = slot_map[key]
        slot_of_shard.append(slot)

        if rows == 0:
            continue

        if chunk_size is None:
            spans = [(0, rows)]
        else:
            if chunk_size <= 0:
                raise ValueError("chunk_size must be a positive int or None")
            spans = [
                (start, min(rows, start + chunk_size))
                for start in range(0, rows, chunk_size)
            ]
        for local_start, local_end in spans:
            blocks.append(
                _Block(
                    slot=slot,
                    shard_index=shard_index,
                    local_start=local_start,
                    local_end=local_end,
                    ord_start=ord_offset + local_start,
                    ord_end=ord_offset + local_end,
                )
            )
        ord_offset += rows

    size = sum(shard_sizes)
    return _SidePlan(
        blocks=blocks,
        size=size,
        shard_sizes=shard_sizes,
        slot_of_shard=slot_of_shard,
        handles=handles,
    )


def _resolve_scale(
    logit_scale: ScaleLike,
    scale: ScaleLike,
    dtype: torch.dtype,
    device: torch.device,
) -> torch.Tensor:
    candidate = logit_scale if logit_scale is not None else scale
    if isinstance(candidate, LogitScale):
        value = candidate()
    elif isinstance(candidate, nn.Module):
        value = candidate()
    elif isinstance(candidate, torch.Tensor):
        value = candidate
    elif candidate is None:
        value = torch.tensor(1.0, dtype=dtype, device=device)
    else:
        value = torch.tensor(float(candidate), dtype=dtype, device=device)
    if not isinstance(value, torch.Tensor):
        value = torch.as_tensor(value)
    if value.ndim != 0:
        raise ValueError(
            f"temperature scale must be a scalar, got shape {tuple(value.shape)}"
        )
    return value.to(dtype=dtype, device=device)


def _resolve_mask(
    mask: MaskLike,
    queries: Sequence[ShardLike],
    keys: Sequence[ShardLike],
    source_ids: Any,
    key_source_ids: Any,
    self_diagonal: bool,
) -> Optional[FalseNegativeMask]:
    if isinstance(mask, FalseNegativeMask):
        return mask
    if callable(mask):
        return _CallableMask(mask)
    if isinstance(mask, torch.Tensor):
        return _GlobalTensorMask(mask)
    if mask is not None:
        raise TypeError(
            "mask must be FalseNegativeMask, a bool Tensor, a callable, or None; "
            f"got {type(mask).__name__}"
        )
    if source_ids is not None or key_source_ids is not None:
        q_src = source_ids
        k_src = key_source_ids if key_source_ids is not None else source_ids
        return FalseNegativeMask(
            q_src, k_src, self_diagonal=self_diagonal, same_source=True
        )
    return FalseNegativeMask.from_shards(
        queries, keys, self_diagonal=self_diagonal, same_source=True
    )


class _CallableMask:
    def __init__(self, fn: Callable[..., torch.Tensor]) -> None:
        self.fn = fn

    def block_exclude(self, q_rows: torch.Tensor, k_rows: torch.Tensor, **_: Any) -> torch.Tensor:
        out = self.fn(q_rows, k_rows)
        if not isinstance(out, torch.Tensor) or out.dtype != torch.bool:
            raise TypeError("mask callable must return a boolean torch.Tensor")
        return out


class _GlobalTensorMask:
    def __init__(self, global_mask: torch.Tensor) -> None:
        if global_mask.dtype != torch.bool:
            raise TypeError("global mask tensor must be boolean")
        self.global_mask = global_mask

    def block_exclude(self, q_rows: torch.Tensor, k_rows: torch.Tensor, **_: Any) -> torch.Tensor:
        return self.global_mask[q_rows, :][:, k_rows]


def _build_plan(
    queries: Sequence[ShardLike],
    keys: Optional[Sequence[ShardLike]],
    *,
    logit_scale: ScaleLike,
    scale: ScaleLike,
    mask: MaskLike,
    source_ids: Any,
    key_source_ids: Any,
    targets: Any,
    self_diagonal: Optional[bool],
    chunk_size: Optional[int],
    eps: float,
    normalize: bool,
    reduction: str,
) -> tuple[ChunkedInfoNCEPlan, list[torch.Tensor], torch.Tensor, Optional[FalseNegativeMask]]:
    if not isinstance(queries, (list, tuple)):
        if isinstance(queries, (torch.Tensor, RemoteGrad)):
            queries = [queries]
        else:
            raise TypeError("queries must be a sequence of shards (or a single shard)")
    if keys is None:
        keys = list(queries)
        same_pool = True
    else:
        if not isinstance(keys, (list, tuple)):
            if isinstance(keys, (torch.Tensor, RemoteGrad)):
                keys = [keys]
            else:
                raise TypeError("keys must be a sequence of shards (or a single shard)")
        same_pool = keys is queries

    if reduction not in ("mean", "sum", "none"):
        raise ValueError(f"reduction must be 'mean', 'sum' or 'none', got {reduction!r}")
    if not (eps >= 0.0):
        raise ValueError("eps must be non-negative")

    first_raw = _unwrap_shard(queries[0])[0] if len(queries) else None
    if first_raw is None:
        raise ValueError("at least one non-empty query shard is required")
    device = first_raw.device
    dtype = first_raw.dtype
    for shard in list(queries) + list(keys):
        raw = _unwrap_shard(shard)[0]
        if raw.device != device:
            raise ValueError("all shards must be on the same device")
        if raw.dtype != dtype:
            raise ValueError(
                "all shards must share dtype for exact alignment; "
                f"got {dtype} and {raw.dtype}"
            )

    use_self_diag = bool(same_pool) if self_diagonal is None else bool(self_diagonal)

    slot_map: dict[int, int] = {}
    slot_z: list[torch.Tensor] = []
    slot_owners: list[Optional[RemoteGrad]] = []

    q_side = _build_side(
        queries,
        chunk_size=chunk_size,
        eps=eps,
        normalize=normalize,
        device=device,
        dtype=dtype,
        slot_map=slot_map,
        slot_z=slot_z,
        slot_owners=slot_owners,
    )
    k_side = _build_side(
        keys,
        chunk_size=chunk_size,
        eps=eps,
        normalize=normalize,
        device=device,
        dtype=dtype,
        slot_map=slot_map,
        slot_z=slot_z,
        slot_owners=slot_owners,
    )

    if q_side.size == 0:
        raise ValueError("query side contains zero rows; InfoNCE is undefined")
    if k_side.size == 0:
        raise ValueError("key side contains zero rows; InfoNCE is undefined")

    if targets is None:
        if q_side.size != k_side.size:
            raise ValueError(
                "targets must be provided when query and key sizes differ "
                f"({q_side.size} vs {k_side.size})"
            )
        pos = torch.arange(q_side.size, device=device, dtype=torch.long)
    else:
        pos = torch.as_tensor(targets, device=device, dtype=torch.long).reshape(-1)
        if pos.numel() != q_side.size:
            raise ValueError(
                f"targets has {pos.numel()} entries but query side has {q_side.size} rows"
            )
        if pos.min() < 0 or pos.max() >= k_side.size:
            raise ValueError("targets contain key ordinals outside the key side")

    mask_obj = _resolve_mask(
        mask, queries, keys, source_ids, key_source_ids, use_self_diag
    )
    scale = _resolve_scale(logit_scale, scale, dtype, device)

    plan = ChunkedInfoNCEPlan(
        query=q_side,
        key=k_side,
        pos=pos,
        self_diagonal=use_self_diag,
        reduction=reduction,
        eps=eps,
        chunk_size=chunk_size,
        slot_owners=slot_owners,
    )
    return plan, slot_z, scale, mask_obj


def _block_exclude(
    mask_obj: Optional[MaskLike],
    plan: ChunkedInfoNCEPlan,
    qb: _Block,
    kb: _Block,
    q_rows: torch.Tensor,
    k_rows: torch.Tensor,
) -> torch.Tensor:
    qc = qb.local_end - qb.local_start
    kc = kb.local_end - kb.local_start
    if mask_obj is None:
        exclude = torch.zeros((qc, kc), dtype=torch.bool, device=q_rows.device)
    elif isinstance(mask_obj, FalseNegativeMask):
        exclude = mask_obj.block_exclude(q_rows, k_rows, device=q_rows.device)
    elif isinstance(mask_obj, (_CallableMask, _GlobalTensorMask)):
        exclude = mask_obj.block_exclude(q_rows, k_rows)
    elif callable(mask_obj):
        exclude = mask_obj(q_rows, k_rows)
    else:
        raise TypeError(f"unsupported mask type {type(mask_obj).__name__}")
    if exclude.shape != (qc, kc):
        raise RuntimeError(
            f"mask block shape {tuple(exclude.shape)} != expected {(qc, kc)}"
        )
    pos_local = plan.pos[q_rows] - kb.ord_start
    hit = (pos_local >= 0) & (pos_local < kc)
    if bool(hit.any()):
        row_idx = torch.nonzero(hit, as_tuple=False).reshape(-1)
        exclude[row_idx, pos_local[row_idx].long()] = False
    return exclude


# ---------------------------------------------------------------------------
# Chunked forward stats and recomputed backward (shared by Function + routes)
# ---------------------------------------------------------------------------


def _forward_chunked(
    plan: ChunkedInfoNCEPlan,
    slot_z: Sequence[torch.Tensor],
    scale: torch.Tensor,
    mask_obj: Optional[MaskLike],
) -> tuple[torch.Tensor, torch.Tensor, torch.Tensor]:
    q_side = plan.query
    device = slot_z[0].device
    dtype = slot_z[0].dtype
    a_size = q_side.size

    row_max = torch.full((a_size,), float("-inf"), dtype=dtype, device=device)
    row_sum = torch.zeros((a_size,), dtype=dtype, device=device)
    pos_logit = torch.zeros((a_size,), dtype=dtype, device=device)
    peak = 0

    for qb in q_side.blocks:
        qz = slot_z[qb.slot][qb.local_start:qb.local_end]
        q_rows = torch.arange(qb.ord_start, qb.ord_end, device=device)
        qc = qb.local_end - qb.local_start
        for kb in plan.key.blocks:
            kz = slot_z[kb.slot][kb.local_start:kb.local_end]
            k_rows = torch.arange(kb.ord_start, kb.ord_end, device=device)
            kc = kb.local_end - kb.local_start

            sim = qz @ kz.t()
            logits = sim * scale
            exclude = _block_exclude(mask_obj, plan, qb, kb, q_rows, k_rows)
            peak = max(peak, int(qc * kc))

            masked_logits = logits.masked_fill(exclude, float("-inf"))
            block_max = masked_logits.amax(dim=1)
            old_max = row_max[q_rows]
            new_max = torch.maximum(old_max, block_max)

            decay = torch.where(
                torch.isfinite(old_max),
                torch.exp(old_max - new_max),
                torch.zeros_like(old_max),
            )
            safe_max = torch.where(
                torch.isfinite(new_max), new_max, torch.zeros_like(new_max)
            )
            exp_shifted = torch.exp(logits - safe_max.unsqueeze(1))
            exp_shifted = exp_shifted.masked_fill(exclude, 0.0)
            block_sum = exp_shifted.sum(dim=1)

            row_sum[q_rows] = row_sum[q_rows] * decay + block_sum
            row_max[q_rows] = new_max

            pos_local = plan.pos[q_rows] - kb.ord_start
            hit = (pos_local >= 0) & (pos_local < kc)
            if bool(hit.any()):
                row_idx = torch.nonzero(hit, as_tuple=False).reshape(-1)
                pos_logit[q_rows[row_idx]] = logits[row_idx, pos_local[row_idx].long()]

    plan.peak_block_elements = peak
    active = torch.isfinite(row_max) & (row_sum > 0)
    safe_sum = torch.where(active, row_sum, torch.ones_like(row_sum))
    row_loss = row_max + torch.log(safe_sum) - pos_logit
    row_loss = torch.where(active, row_loss, torch.zeros_like(row_loss))

    if plan.reduction == "mean":
        loss = row_loss.sum() / a_size
    elif plan.reduction == "sum":
        loss = row_loss.sum()
    else:
        loss = row_loss
    return loss, row_max, row_sum


def _backward_chunked(
    plan: ChunkedInfoNCEPlan,
    slot_z: Sequence[torch.Tensor],
    scale: torch.Tensor,
    row_max: torch.Tensor,
    row_sum: torch.Tensor,
    grad_output: torch.Tensor,
    mask_obj: Optional[MaskLike],
) -> tuple[list[torch.Tensor], torch.Tensor]:
    q_side = plan.query
    device = slot_z[0].device
    dtype = slot_z[0].dtype
    a_size = q_side.size

    grad_slots = [torch.zeros_like(z) for z in slot_z]
    grad_scale = torch.zeros((), dtype=dtype, device=device)

    if plan.reduction == "mean":
        coef = grad_output.reshape(()).to(dtype=dtype, device=device) / a_size
    elif plan.reduction == "sum":
        coef = grad_output.reshape(()).to(dtype=dtype, device=device)
    else:
        coef = grad_output.reshape(-1).to(dtype=dtype, device=device)

    for qb in q_side.blocks:
        qz = slot_z[qb.slot][qb.local_start:qb.local_end]
        q_rows = torch.arange(qb.ord_start, qb.ord_end, device=device)
        qc = qb.local_end - qb.local_start
        for kb in plan.key.blocks:
            kz = slot_z[kb.slot][kb.local_start:kb.local_end]
            k_rows = torch.arange(kb.ord_start, kb.ord_end, device=device)
            kc = kb.local_end - kb.local_start

            sim = qz @ kz.t()
            logits = sim * scale
            exclude = _block_exclude(mask_obj, plan, qb, kb, q_rows, k_rows)

            m = row_max[q_rows]
            z_den = row_sum[q_rows].clamp_min(torch.finfo(dtype).tiny)
            probs = torch.exp(logits - m.unsqueeze(1))
            probs = probs.masked_fill(exclude, 0.0)
            probs = probs / z_den.unsqueeze(1)

            grad_logits = probs
            pos_local = plan.pos[q_rows] - kb.ord_start
            hit = (pos_local >= 0) & (pos_local < kc)
            if bool(hit.any()):
                row_idx = torch.nonzero(hit, as_tuple=False).reshape(-1)
                grad_logits[row_idx, pos_local[row_idx].long()] -= 1.0

            if plan.reduction == "none":
                grad_logits = grad_logits * coef[q_rows].unsqueeze(1)
            else:
                grad_logits = grad_logits * coef

            d_query = scale * (grad_logits @ kz)
            d_key = scale * (grad_logits.t() @ qz)

            grad_slots[qb.slot][qb.local_start : qb.local_end].add_(d_query)
            grad_slots[kb.slot][kb.local_start : kb.local_end].add_(d_key)
            grad_scale = grad_scale + (grad_logits * sim).sum()

    return grad_slots, grad_scale


class _ChunkedInfoNCEFunction(torch.autograd.Function):
    @staticmethod
    def forward(ctx, plan, mask_obj, *args):
        slot_z = list(args[:-1])
        scale = args[-1]
        with torch.no_grad():
            loss, row_max, row_sum = _forward_chunked(plan, slot_z, scale, mask_obj)
        ctx.plan = plan
        ctx.mask_obj = mask_obj
        ctx.save_for_backward(*slot_z, scale, row_max, row_sum)
        return loss

    @staticmethod
    def backward(ctx, grad_output):
        plan = ctx.plan
        saved = ctx.saved_tensors
        n_slots = len(plan.slot_owners)
        slot_z = list(saved[:n_slots])
        scale = saved[n_slots]
        row_max = saved[n_slots + 1]
        row_sum = saved[n_slots + 2]
        mask_obj = ctx.mask_obj
        with torch.no_grad():
            grad_slots, grad_scale = _backward_chunked(
                plan, slot_z, scale, row_max, row_sum, grad_output, mask_obj
            )
        return (None, None, *grad_slots, grad_scale)


def _run_chunked(
    plan: ChunkedInfoNCEPlan,
    slot_z: list[torch.Tensor],
    scale: torch.Tensor,
    mask_obj: Optional[FalseNegativeMask],
) -> torch.Tensor:
    return _ChunkedInfoNCEFunction.apply(plan, mask_obj, *slot_z, scale)


# ---------------------------------------------------------------------------
# Public functional entry points
# ---------------------------------------------------------------------------


def chunked_info_nce(
    queries: Sequence[ShardLike],
    keys: Optional[Sequence[ShardLike]] = None,
    *,
    logit_scale: ScaleLike = None,
    scale: ScaleLike = None,
    mask: MaskLike = None,
    source_ids: Any = None,
    key_source_ids: Any = None,
    targets: Any = None,
    self_diagonal: Optional[bool] = None,
    chunk_size: Optional[int] = None,
    eps: float = 1e-12,
    normalize: bool = True,
    reduction: str = "mean",
    temperature: Optional[float] = None,
    tau: Optional[float] = None,
    return_debug: bool = False,
) -> Union[torch.Tensor, tuple[torch.Tensor, ChunkedInfoNCEPlan]]:
    """Compute the global chunked InfoNCE loss over replica shards.

    ``queries`` and ``keys`` are sequences of per-replica embedding shards
    (each a ``[m_r, D]`` tensor or :class:`RemoteGrad`).  Empty shards are
    allowed; global ordinal offsets are derived from the passed order, so
    uneven splits and permutations are handled correctly.

    The returned scalar is fully differentiable: ``loss.backward()`` routes
    the exact gradient of every normalized shard (and through
    :class:`LogitScale` to its temperature parameter) to the owning leaf.

    Set ``return_debug=True`` to also receive the resolved
    :class:`ChunkedInfoNCEPlan` (including ``peak_block_elements``).
    """
    if logit_scale is None and scale is None and (
        temperature is not None or tau is not None
    ):
        logit_scale = LogitScale(
            init_temperature=temperature if temperature is not None else tau
        )
    plan, slot_z, scale_tensor, mask_obj = _build_plan(
        queries,
        keys,
        logit_scale=logit_scale,
        scale=scale,
        mask=mask,
        source_ids=source_ids,
        key_source_ids=key_source_ids,
        targets=targets,
        self_diagonal=self_diagonal,
        chunk_size=chunk_size,
        eps=eps,
        normalize=normalize,
        reduction=reduction,
    )
    loss = _run_chunked(plan, slot_z, scale_tensor, mask_obj)
    if return_debug:
        return loss, plan
    return loss


chunked_infonce = chunked_info_nce
info_nce_loss = chunked_info_nce


@torch.no_grad()
def chunked_infonce_remote_routes(
    queries: Sequence[ShardLike],
    keys: Optional[Sequence[ShardLike]] = None,
    *,
    logit_scale: ScaleLike = None,
    scale: ScaleLike = None,
    mask: MaskLike = None,
    source_ids: Any = None,
    key_source_ids: Any = None,
    targets: Any = None,
    self_diagonal: Optional[bool] = None,
    chunk_size: Optional[int] = None,
    eps: float = 1e-12,
    normalize: bool = True,
    reduction: str = "mean",
) -> tuple[torch.Tensor, torch.Tensor, list[RemoteGradient]]:
    """Graph-free chunked loss with explicit per-replica gradient routes.

    Returns ``(loss, scale_grad, routes)`` where ``routes`` contains one
    :class:`RemoteGradient` per unique :class:`RemoteGrad` owner, carrying
    ``dL/d(normalized_shard)`` accumulated across every block that touched
    that shard (including both query and key contributions for self-pools).
    The scheduler ships each payload to the owning replica.
    """
    plan, slot_z_graph, scale_tensor, mask_obj = _build_plan(
        queries,
        keys,
        logit_scale=logit_scale,
        scale=scale,
        mask=mask,
        source_ids=source_ids,
        key_source_ids=key_source_ids,
        targets=targets,
        self_diagonal=self_diagonal,
        chunk_size=chunk_size,
        eps=eps,
        normalize=normalize,
        reduction=reduction,
    )
    slot_z = [z.detach() for z in slot_z_graph]
    scale_value = scale_tensor.detach()
    loss, row_max, row_sum = _forward_chunked(plan, slot_z, scale_value, mask_obj)
    grad_output = torch.ones_like(loss)
    grad_slots, grad_scale = _backward_chunked(
        plan, slot_z, scale_value, row_max, row_sum, grad_output, mask_obj
    )
    routes: list[RemoteGradient] = []
    seen_owners: set[int] = set()
    for slot, owner in enumerate(plan.slot_owners):
        if owner is None:
            continue
        if id(owner) in seen_owners:
            continue
        seen_owners.add(id(owner))
        routes.append(
            RemoteGradient(
                replica_id=owner.replica_id,
                name=owner.name,
                offset=owner.offset,
                grad=grad_slots[slot].detach(),
            )
        )
    return loss.detach(), grad_scale.detach(), routes


# ---------------------------------------------------------------------------
# Modules
# ---------------------------------------------------------------------------


class ChunkedInfoNCE(nn.Module):
    """One-directional chunked InfoNCE module.

    Parameters
    ----------
    logit_scale:
        A :class:`LogitScale` (or any scalar-producing module/tensor).  If
        omitted a fresh :class:`LogitScale(init_scale=1.0)` is created and
        registered as ``self.logit_scale``.
    mask:
        Default :class:`FalseNegativeMask` used when a call does not pass one.
    chunk_size:
        Optional sub-block row width; ``None`` uses replica-shard blocks.
    eps:
        L2-normalization epsilon (matches ``F.normalize``).
    reduction:
        ``"mean"`` (default), ``"sum"`` or ``"none"``.
    """

    def __init__(
        self,
        logit_scale: ScaleLike = None,
        *,
        mask: MaskLike = None,
        chunk_size: Optional[int] = None,
        eps: float = 1e-12,
        normalize: bool = True,
        reduction: str = "mean",
        temperature: Optional[float] = None,
        tau: Optional[float] = None,
    ) -> None:
        super().__init__()
        if logit_scale is None:
            if temperature is not None or tau is not None:
                self.logit_scale: ScaleLike = LogitScale(
                    init_temperature=temperature if temperature is not None else tau
                )
            else:
                self.logit_scale = LogitScale(init_scale=1.0)
        elif isinstance(logit_scale, LogitScale):
            self.logit_scale = logit_scale
        elif isinstance(logit_scale, nn.Module):
            self.logit_scale = logit_scale
        elif isinstance(logit_scale, torch.Tensor):
            # An nn.Parameter is registered by nn.Module.__setattr__; a plain
            # tensor stays connected to the autograd graph when used.
            self.logit_scale = logit_scale
        else:
            self.register_buffer("_fixed_scale", torch.tensor(float(logit_scale)))
            self.logit_scale = None
        self.mask = mask
        self.chunk_size = chunk_size
        self.eps = eps
        self.normalize = normalize
        self.reduction = reduction
        self.last_peak_block_elements: int = 0
        self.last_plan: Optional[ChunkedInfoNCEPlan] = None

    def _scale_arg(self) -> ScaleLike:
        return self.logit_scale if self.logit_scale is not None else self._fixed_scale

    def forward(
        self,
        queries: Sequence[ShardLike],
        keys: Optional[Sequence[ShardLike]] = None,
        *,
        mask: MaskLike = None,
        source_ids: Any = None,
        key_source_ids: Any = None,
        targets: Any = None,
        self_diagonal: Optional[bool] = None,
        chunk_size: Optional[int] = None,
        reduction: Optional[str] = None,
    ) -> torch.Tensor:
        loss, plan = chunked_info_nce(
            queries,
            keys,
            logit_scale=self._scale_arg(),
            mask=self.mask if mask is None else mask,
            source_ids=source_ids,
            key_source_ids=key_source_ids,
            targets=targets,
            self_diagonal=self_diagonal,
            chunk_size=self.chunk_size if chunk_size is None else chunk_size,
            eps=self.eps,
            normalize=self.normalize,
            reduction=self.reduction if reduction is None else reduction,
            return_debug=True,
        )
        self.last_plan = plan
        self.last_peak_block_elements = plan.peak_block_elements
        return loss


class SymmetricContrastive(nn.Module):
    """Bidirectional symmetric contrastive loss (CLIP-style).

    Computes ``w_ab * InfoNCE(q->k) + w_ba * InfoNCE(k->q)`` with the two
    directions sharing one :class:`LogitScale`.  Both directions use the same
    chunked engine and block memory bound.  Source masks are swapped for the
    reverse direction so same-source filtering is direction-consistent.
    """

    def __init__(
        self,
        logit_scale: ScaleLike = None,
        *,
        mask: MaskLike = None,
        chunk_size: Optional[int] = None,
        eps: float = 1e-12,
        normalize: bool = True,
        reduction: str = "mean",
        temperature: Optional[float] = None,
        tau: Optional[float] = None,
        weight_ab: float = 0.5,
        weight_ba: float = 0.5,
    ) -> None:
        super().__init__()
        if logit_scale is None:
            if temperature is not None or tau is not None:
                self.logit_scale: ScaleLike = LogitScale(
                    init_temperature=temperature if temperature is not None else tau
                )
            else:
                self.logit_scale = LogitScale(init_scale=1.0)
        elif isinstance(logit_scale, LogitScale):
            self.logit_scale = logit_scale
        elif isinstance(logit_scale, nn.Module):
            self.logit_scale = logit_scale
        elif isinstance(logit_scale, torch.Tensor):
            self.logit_scale = logit_scale
        else:
            self.register_buffer("_fixed_scale", torch.tensor(float(logit_scale)))
            self.logit_scale = None
        self.mask = mask
        self.chunk_size = chunk_size
        self.eps = eps
        self.normalize = normalize
        self.reduction = reduction
        self.weight_ab = float(weight_ab)
        self.weight_ba = float(weight_ba)
        self.last_peak_block_elements: int = 0

    def _scale_arg(self) -> ScaleLike:
        return self.logit_scale if self.logit_scale is not None else self._fixed_scale

    def _mask_for_reverse(self, mask: MaskLike) -> MaskLike:
        if isinstance(mask, FalseNegativeMask):
            return mask.swapped()
        return mask

    def forward(
        self,
        image_shards: Sequence[ShardLike],
        text_shards: Optional[Sequence[ShardLike]] = None,
        *,
        mask: MaskLike = None,
        source_ids: Any = None,
        key_source_ids: Any = None,
        targets: Any = None,
        reverse_targets: Any = None,
        self_diagonal: Optional[bool] = False,
        chunk_size: Optional[int] = None,
        reduction: Optional[str] = None,
    ) -> torch.Tensor:
        if text_shards is None:
            text_shards = list(image_shards)
        active_mask = self.mask if mask is None else mask
        active_chunk = self.chunk_size if chunk_size is None else chunk_size
        active_reduction = self.reduction if reduction is None else reduction

        loss_ab, plan_ab = chunked_info_nce(
            image_shards,
            text_shards,
            logit_scale=self._scale_arg(),
            mask=active_mask,
            source_ids=source_ids,
            key_source_ids=key_source_ids,
            targets=targets,
            self_diagonal=self_diagonal,
            chunk_size=active_chunk,
            eps=self.eps,
            normalize=self.normalize,
            reduction=active_reduction,
            return_debug=True,
        )
        loss_ba, plan_ba = chunked_info_nce(
            text_shards,
            image_shards,
            logit_scale=self._scale_arg(),
            mask=self._mask_for_reverse(active_mask),
            source_ids=key_source_ids if key_source_ids is not None else source_ids,
            key_source_ids=source_ids,
            targets=reverse_targets,
            self_diagonal=self_diagonal,
            chunk_size=active_chunk,
            eps=self.eps,
            normalize=self.normalize,
            reduction=active_reduction,
            return_debug=True,
        )
        self.last_peak_block_elements = max(
            plan_ab.peak_block_elements, plan_ba.peak_block_elements
        )
        return self.weight_ab * loss_ab + self.weight_ba * loss_ba


def chunked_infonce_symmetry(
    image_shards: Sequence[ShardLike],
    text_shards: Sequence[ShardLike],
    logit_scale: ScaleLike = None,
    **kwargs: Any,
) -> torch.Tensor:
    """Functional wrapper around :class:`SymmetricContrastive`."""
    return SymmetricContrastive(
        logit_scale=logit_scale,
        chunk_size=kwargs.pop("chunk_size", None),
        eps=kwargs.pop("eps", 1e-12),
        normalize=kwargs.pop("normalize", True),
        reduction=kwargs.pop("reduction", "mean"),
        mask=kwargs.pop("mask", None),
    )(image_shards, text_shards, **kwargs)


# Short aliases for schedulers / verifiers that use alternate naming.
ChunkedInfoNCELoss = ChunkedInfoNCE
InfoNCE = ChunkedInfoNCE
SymmetricInfoNCE = SymmetricContrastive
symmetric_contrastive = chunked_infonce_symmetry
