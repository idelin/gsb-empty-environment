"""Content-addressed deterministic RNG coordination for nested replay.

The key design rule is that a random mask is identified by the *global* sample
identity, the stable module/branch path, the logical draw and the step.  It is
never identified by the current micro-batch ordinal, shard ordinal or replay
count.  Consequently the same mask is produced by the reference execution, by
an uneven micro-batch split, by an empty shard and by checkpoint rematerialization.
"""

from __future__ import annotations

import hashlib
import json
from dataclasses import dataclass, field
from typing import Any, Mapping, Sequence

import torch

NAMESPACE = "nested-rng-checkpoint/v1"


class RNGCoordinationError(RuntimeError):
    """Raised when a logical RNG request cannot be mapped safely."""


def _canonical(value: Any) -> str:
    if isinstance(value, (tuple, set)):
        value = list(value)
    return json.dumps(
        value,
        sort_keys=True,
        separators=(",", ":"),
        ensure_ascii=False,
        default=str,
    )


def stable_seed(*parts: Any, base_seed: int | None = None) -> int:
    """Return a stable 63-bit seed for a logical RNG stream."""

    digest = hashlib.blake2b(digest_size=16)
    digest.update(NAMESPACE.encode("utf-8"))
    if base_seed is not None:
        digest.update(str(int(base_seed)).encode("utf-8"))
    for part in parts:
        digest.update(_canonical(part).encode("utf-8"))
        digest.update(b"\x00")
    return int.from_bytes(digest.digest()[:8], byteorder="little") & ((1 << 63) - 1)


@dataclass(frozen=True)
class RNGKey:
    """Fully qualified identity of one logical random draw family."""

    seed: int
    step: int
    scope: str
    operation: str
    sample_id: int | None = None
    branch: str | int | None = None
    draw_index: int = 0
    rate: float | None = None

    def material_seed(self) -> int:
        return stable_seed(
            self.step,
            self.scope,
            self.operation,
            self.sample_id,
            self.branch,
            self.draw_index,
            self.rate,
            base_seed=self.seed,
        )

    def token(self) -> str:
        return "|".join(
            [
                f"step={self.step}",
                f"scope={self.scope}",
                f"op={self.operation}",
                f"sample={self.sample_id}",
                f"branch={self.branch}",
                f"draw={self.draw_index}",
                f"rate={self.rate}",
            ]
        )


@dataclass
class RNGEvent:
    key_token: str
    kind: str
    shape: tuple[int, ...]
    rate: float | None = None


@dataclass
class RNGStateSnapshot:
    step: int
    global_cpu_state: torch.Tensor
    stream_states: dict[str, torch.Tensor] = field(default_factory=dict)


class CoordinatedRNGStream:
    """A CPU ``torch.Generator`` whose initial state is a logical key."""

    def __init__(self, key: RNGKey):
        self.key = key
        self.generator = torch.Generator(device=torch.device("cpu"))
        self.generator.manual_seed(key.material_seed())

    def rand(self, shape: Sequence[int], dtype: torch.dtype = torch.float32) -> torch.Tensor:
        return torch.rand(
            tuple(int(dim) for dim in shape),
            generator=self.generator,
            dtype=dtype,
            device=torch.device("cpu"),
        )

    def keep_mask(self, shape: Sequence[int], keep_probability: float, dtype: torch.dtype) -> torch.Tensor:
        uniform = self.rand(shape, dtype=torch.float32)
        return (uniform < float(keep_probability)).to(dtype=dtype)

    def scalar_keep(self, keep_probability: float, dtype: torch.dtype) -> torch.Tensor:
        return self.keep_mask((), keep_probability, dtype)

    def state(self) -> torch.Tensor:
        return self.generator.get_state().clone()

    def load_state(self, state: torch.Tensor) -> None:
        self.generator.set_state(state)


class RNGCoordinator:
    """Coordinate logical streams and optionally snapshot mutable stream state.

    Mask helpers used by the model create a fresh keyed stream for each global
    sample.  This makes original forward, checkpoint replay and arbitrary
    micro-batch grouping idempotent.  ``get_stream`` is provided for engine code
    that prefers a persistent stateful stream; its state can be snapshotted and
    restored around a replay boundary.
    """

    def __init__(self, seed: int = 0, step: int = 0, audit: bool = False):
        self.seed = int(seed)
        self.step = int(step)
        self.audit = bool(audit)
        self.events: list[RNGEvent] = []
        self._streams: dict[str, CoordinatedRNGStream] = {}

    def set_step(self, step: int) -> None:
        self.step = int(step)

    def key(
        self,
        scope: str,
        operation: str,
        *,
        sample_id: int | None = None,
        branch: str | int | None = None,
        draw_index: int = 0,
        rate: float | None = None,
    ) -> RNGKey:
        return RNGKey(
            seed=self.seed,
            step=self.step,
            scope=str(scope),
            operation=str(operation),
            sample_id=None if sample_id is None else int(sample_id),
            branch=branch,
            draw_index=int(draw_index),
            rate=None if rate is None else float(rate),
        )

    def stream_for_key(self, key: RNGKey) -> CoordinatedRNGStream:
        return CoordinatedRNGStream(key)

    def get_stream(self, name: str) -> CoordinatedRNGStream:
        if name not in self._streams:
            key = self.key("stateful-stream", name)
            self._streams[name] = CoordinatedRNGStream(key)
        return self._streams[name]

    def snapshot(self) -> RNGStateSnapshot:
        return RNGStateSnapshot(
            step=self.step,
            global_cpu_state=torch.random.get_rng_state().clone(),
            stream_states={name: stream.state() for name, stream in self._streams.items()},
        )

    def restore(self, snapshot: RNGStateSnapshot) -> None:
        self.step = int(snapshot.step)
        torch.random.set_rng_state(snapshot.global_cpu_state)
        for name, state in snapshot.stream_states.items():
            if name not in self._streams:
                self._streams[name] = CoordinatedRNGStream(self.key("stateful-stream", name))
            self._streams[name].load_state(state)

    def _sample_ids(self, sample_ids: Sequence[int] | torch.Tensor, batch_size: int) -> list[int]:
        if isinstance(sample_ids, torch.Tensor):
            ids = [int(value) for value in sample_ids.detach().cpu().tolist()]
        else:
            ids = [int(value) for value in sample_ids]
        if len(ids) != batch_size:
            raise RNGCoordinationError(
                f"sample_id count {len(ids)} does not match batch size {batch_size}"
            )
        if len(set(ids)) != len(ids):
            raise RNGCoordinationError(f"duplicate global sample ids in one micro-batch: {ids}")
        return ids

    def dropout_keep_masks(
        self,
        x: torch.Tensor,
        dropout_probability: float,
        *,
        scope: str,
        sample_ids: Sequence[int] | torch.Tensor,
        branch: str | int | None = None,
    ) -> torch.Tensor:
        """Return an exact-shape inverted-dropout keep mask for every row."""

        probability = float(dropout_probability)
        if not 0.0 <= probability < 1.0:
            raise ValueError("dropout probability must be in [0, 1)")
        if x.shape[0] == 0:
            return torch.empty_like(x, dtype=torch.bool)
        if probability == 0.0:
            return torch.ones(x.shape, dtype=torch.bool, device=x.device)

        ids = self._sample_ids(sample_ids, x.shape[0])
        keep_probability = 1.0 - probability
        masks: list[torch.Tensor] = []
        for row_index, sample_id in enumerate(ids):
            key = self.key(
                scope,
                "dropout_keep",
                sample_id=sample_id,
                branch=branch,
                rate=probability,
            )
            stream = self.stream_for_key(key)
            mask = stream.keep_mask(x[row_index].shape, keep_probability, torch.bool)
            masks.append(mask)
            if self.audit:
                self.events.append(RNGEvent(key.token(), "dropout", tuple(x[row_index].shape), probability))

        mask = torch.stack(masks, dim=0)
        if mask.shape != x.shape:
            raise RNGCoordinationError(
                f"dropout mask shape {tuple(mask.shape)} does not match activation {tuple(x.shape)}"
            )
        return mask

    def stochastic_depth_keep(
        self,
        residual: torch.Tensor,
        drop_probability: float,
        *,
        scope: str,
        sample_ids: Sequence[int] | torch.Tensor,
        branch: str | int | None = None,
        active: torch.Tensor | Sequence[bool] | None = None,
    ) -> torch.Tensor:
        """Return per-sample scalar keep decisions shaped for broadcasting."""

        probability = float(drop_probability)
        if not 0.0 <= probability <= 1.0:
            raise ValueError("stochastic depth probability must be in [0, 1]")
        batch_size = residual.shape[0]
        if batch_size == 0:
            return torch.empty((0,), dtype=residual.dtype, device=residual.device)

        ids = self._sample_ids(sample_ids, batch_size)
        if active is None:
            active_bool = torch.ones(batch_size, dtype=torch.bool, device=residual.device)
        elif isinstance(active, torch.Tensor):
            active_bool = active.detach().to(device=residual.device, dtype=torch.bool).reshape(-1)
        else:
            active_bool = torch.tensor(list(active), dtype=torch.bool, device=residual.device)
        if active_bool.shape != (batch_size,):
            raise RNGCoordinationError(
                f"conditional active mask shape {tuple(active_bool.shape)} != batch ({batch_size},)"
            )

        keep = torch.zeros(batch_size, dtype=residual.dtype, device=residual.device)
        if probability == 0.0:
            return active_bool.to(dtype=residual.dtype)
        if probability == 1.0:
            return keep

        keep_probability = 1.0 - probability
        for row_index, sample_id in enumerate(ids):
            if not bool(active_bool[row_index]):
                continue
            key = self.key(
                scope,
                "stochastic_depth_keep",
                sample_id=sample_id,
                branch=branch,
                rate=probability,
            )
            stream = self.stream_for_key(key)
            keep[row_index] = stream.scalar_keep(keep_probability, residual.dtype)
            if self.audit:
                self.events.append(RNGEvent(key.token(), "stochastic_depth", (), probability))
        return keep


def coordinated_dropout(
    x: torch.Tensor,
    probability: float,
    coordinator: RNGCoordinator,
    scope: str,
    sample_ids: Sequence[int] | torch.Tensor,
    branch: str | int | None = None,
    training: bool = True,
) -> torch.Tensor:
    """Functional inverted dropout with stable per-sample masks."""

    if not training or probability == 0.0:
        return x
    mask = coordinator.dropout_keep_masks(
        x,
        probability,
        scope=scope,
        sample_ids=sample_ids,
        branch=branch,
    )
    scale = 1.0 / (1.0 - float(probability))
    return x * mask.to(dtype=x.dtype) * scale


def coordinated_stochastic_depth(
    residual: torch.Tensor,
    drop_probability: float,
    coordinator: RNGCoordinator,
    scope: str,
    sample_ids: Sequence[int] | torch.Tensor,
    branch: str | int | None = None,
    active: torch.Tensor | Sequence[bool] | None = None,
    training: bool = True,
) -> torch.Tensor:
    """Apply scaled per-sample branch survival without broadcast ambiguity."""

    if not training or drop_probability == 0.0:
        return residual
    keep = coordinator.stochastic_depth_keep(
        residual,
        drop_probability,
        scope=scope,
        sample_ids=sample_ids,
        branch=branch,
        active=active,
    )
    if float(drop_probability) >= 1.0:
        return torch.zeros_like(residual)
    scale = 1.0 / (1.0 - float(drop_probability))
    shape = (residual.shape[0],) + (1,) * (residual.ndim - 1)
    return residual * keep.reshape(shape) * scale


RNGStream = CoordinatedRNGStream
RNGStateCoordinator = RNGCoordinator
