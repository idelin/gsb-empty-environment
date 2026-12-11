"""Sharded AdamW with global clipping and global non-finite-step handling.

The implementation is intentionally dependency free apart from PyTorch.  It
keeps optimizer state only for parameters owned by a shard.  Global decisions
(whether any gradient is non-finite, and the global gradient norm used for
clipping) are obtained with a single small scalar collective.
"""

from __future__ import annotations

import math
import weakref
from collections import defaultdict
from collections.abc import Mapping as MappingABC
from dataclasses import dataclass
from typing import Iterable, Iterator, List, Mapping, MutableMapping, Optional, Sequence

import torch

from .communication import Collective, NullCollective, TorchDistributedCollective


_FOREACH_DTYPE_CACHE: dict[torch.dtype, bool] = {}
_NORM_CHUNK_ELEMENTS = 1_048_576
_LOCAL_GROUP_REGISTRY: "weakref.WeakValueDictionary[tuple, object]" = (
    weakref.WeakValueDictionary()
)


def _shared_local_collective(
    scope: tuple, world_size: int, rank: int
) -> Collective:
    """Share one thread collective among rank-local optimizers in a group."""

    from .communication import LocalCollective, LocalCollectiveGroup

    key = (scope, world_size)
    group = _LOCAL_GROUP_REGISTRY.get(key)
    if group is None:
        group = LocalCollectiveGroup(world_size)
        _LOCAL_GROUP_REGISTRY[key] = group
    return LocalCollective(world_size, rank, group=group)  # type: ignore[arg-type]


def _foreach_supported(dtype: torch.dtype) -> bool:
    """Return whether the foreach kernels needed by the update work for dtype."""

    cached = _FOREACH_DTYPE_CACHE.get(dtype)
    if cached is not None:
        return cached

    required = (
        "_foreach_mul_",
        "_foreach_add_",
        "_foreach_addcmul_",
        "_foreach_sqrt",
        "_foreach_div_",
        "_foreach_addcdiv_",
    )
    if not all(hasattr(torch, name) for name in required):
        _FOREACH_DTYPE_CACHE[dtype] = False
        return False

    try:
        params = [torch.ones(3, dtype=dtype), torch.ones((), dtype=dtype)]
        grads = [torch.full_like(p, 0.25) for p in params]
        exp_avg = [torch.zeros_like(p) for p in params]
        exp_avg_sq = [torch.zeros_like(p) for p in params]
        steps = [torch.zeros((), dtype=torch.float32) for _ in params]

        torch._foreach_mul_(params, 0.9)
        torch._foreach_add_(grads, params, alpha=0.1)
        torch._foreach_add_(steps, 1.0)
        torch._foreach_mul_(exp_avg, 0.9)
        torch._foreach_add_(exp_avg, grads, alpha=0.1)
        torch._foreach_mul_(exp_avg_sq, 0.999)
        torch._foreach_addcmul_(exp_avg_sq, grads, grads, value=0.001)
        denom = torch._foreach_sqrt(exp_avg_sq)
        torch._foreach_div_(denom, [1.0, 1.0])
        torch._foreach_add_(denom, 1e-8)
        torch._foreach_addcdiv_(params, exp_avg, denom, [-0.1, -0.1])
    except Exception:
        _FOREACH_DTYPE_CACHE[dtype] = False
    else:
        _FOREACH_DTYPE_CACHE[dtype] = True
    return _FOREACH_DTYPE_CACHE[dtype]


def _squared_norm(value: torch.Tensor) -> float:
    """Accurately reduce ``sum(value ** 2)`` without a full-size float64 copy."""

    value = value.detach()
    if value.numel() <= _NORM_CHUNK_ELEMENTS:
        return float(torch.sum(value.to(torch.float64).square()).item())

    flat = value.reshape(-1)
    total = 0.0
    for chunk in flat.split(_NORM_CHUNK_ELEMENTS):
        total += float(torch.sum(chunk.to(torch.float64).square()).item())
    return total


@dataclass
class _Entry:
    index: int
    param: torch.Tensor
    group_index: int


def assign_parameter_shards(
    params: Sequence[torch.Tensor],
    num_shards: int,
    strategy: str = "round_robin",
) -> List[List[int]]:
    """Assign whole parameters to shards.

    Whole parameters are kept intact so that a parameter's optimizer state is
    independent of the world size.  ``round_robin`` is deterministic and
    allows fully frozen empty shards.  ``balanced`` greedily balances element
    counts while retaining deterministic tie-breaking.
    """

    if num_shards < 1:
        raise ValueError("num_shards must be >= 1")
    if strategy not in {"round_robin", "balanced"}:
        raise ValueError("strategy must be 'round_robin' or 'balanced'")

    shards: List[List[int]] = [[] for _ in range(num_shards)]
    if strategy == "round_robin":
        for index in range(len(params)):
            shards[index % num_shards].append(index)
        return shards

    loads = [0] * num_shards
    order = sorted(range(len(params)), key=lambda i: (-params[i].numel(), i))
    for index in order:
        target = min(range(num_shards), key=lambda s: (loads[s], s))
        shards[target].append(index)
        loads[target] += params[index].numel()
    for shard in shards:
        shard.sort()
    return shards


class ShardedAdamW:
    """AdamW with shard-local state and optional in-process shard simulation.

    Two modes are available:

    * **Orchestrated local mode** (default): ``shard_index`` is omitted.  A
      single object owns all shard partitions and :meth:`step` drives them in
      lock step.  This is the easiest way to run or test a multi-shard update
      on one CPU.
    * **Rank-local mode**: pass ``shard_index`` (and usually a
      :class:`~sharded_adamw.communication.Collective`).  The object stores
      state only for its own shard and requires all ranks to call
      :meth:`step` together.

    Parameters with ``grad is None`` (including frozen parameters) never
    receive state and never advance their per-parameter step counter.  If any
    active gradient on any shard is non-finite, every shard skips the entire
    step, so moments and step counters remain in lock step.
    """

    def __init__(
        self,
        params: Iterable[torch.Tensor] | Iterable[Mapping],
        lr: float = 1e-3,
        betas: tuple[float, float] = (0.9, 0.999),
        eps: float = 1e-8,
        weight_decay: float = 1e-2,
        max_grad_norm: Optional[float] = None,
        num_shards: int = 1,
        shard_index: Optional[int] = None,
        collective: Optional[Collective] = None,
        shard_strategy: str = "round_robin",
        decoupled_weight_decay: bool = True,
        skip_nonfinite: bool = True,
        sync_parameters: bool = False,
        foreach: bool = True,
        step_dtype: torch.dtype = torch.float32,
        local_params_only: bool = False,
    ) -> None:
        if num_shards < 1:
            raise ValueError("num_shards must be >= 1")
        if max_grad_norm is not None and max_grad_norm <= 0:
            raise ValueError("max_grad_norm must be positive or None")
        if not (0.0 <= betas[0] < 1.0 and 0.0 <= betas[1] < 1.0):
            raise ValueError("betas must satisfy 0 <= beta < 1")
        if eps < 0:
            raise ValueError("eps must be non-negative")
        if step_dtype not in (torch.float32, torch.float64):
            raise ValueError("step_dtype must be torch.float32 or torch.float64")

        defaults = {
            "lr": float(lr),
            "betas": (float(betas[0]), float(betas[1])),
            "eps": float(eps),
            "weight_decay": float(weight_decay),
        }
        self.defaults = dict(defaults)
        self.param_groups: list[dict] = self._normalize_param_groups(params, defaults)
        self.state: MutableMapping[torch.Tensor, dict] = defaultdict(dict)

        entries: list[_Entry] = []
        seen: set[int] = set()
        for group_index, group in enumerate(self.param_groups):
            for param in group["params"]:
                if not isinstance(param, torch.Tensor):
                    raise TypeError("optimizer parameters must be torch.Tensor instances")
                if param.is_sparse:
                    raise TypeError("sparse parameters are not supported")
                if torch.is_complex(param):
                    raise TypeError("complex parameters are not supported")
                if id(param) in seen:
                    raise ValueError("a parameter appears more than once in the optimizer")
                seen.add(id(param))
                entries.append(_Entry(len(entries), param, group_index))

        if not entries:
            raise ValueError("optimizer got an empty parameter list")

        self._entries = entries
        self.params = [entry.param for entry in entries]
        self._entry_by_param = {entry.param: entry for entry in entries}
        self._entry_by_id = {id(entry.param): entry for entry in entries}

        # An explicit collective implies rank-local behavior.  Otherwise the
        # default is the convenient orchestrated local mode.
        if collective is not None:
            if shard_index is None:
                shard_index = collective.rank
            elif collective.world_size > 1 and shard_index != collective.rank:
                raise ValueError(
                    "shard_index must match collective.rank in rank-local mode"
                )
            if collective.world_size > 1 and num_shards != collective.world_size:
                if num_shards == 1:
                    num_shards = collective.world_size
                else:
                    raise ValueError(
                        "num_shards must match collective.world_size "
                        f"({num_shards} != {collective.world_size})"
                    )
            rank_local = True
        elif shard_index is not None:
            rank_local = True
            if num_shards != 1:
                # Thread-based local collectives are usable when every rank
                # enters step() concurrently.  For the common single-thread
                # case, omit shard_index and use the orchestrated mode.
                scope = (
                    ("local_params_only", num_shards)
                    if local_params_only
                    else (id(entries[0].param), len(entries))
                )
                collective = _shared_local_collective(
                    scope, num_shards, shard_index
                )
            else:
                collective = NullCollective()
        else:
            rank_local = False
            collective = NullCollective()

        self.num_shards = int(num_shards)
        self.shard_index = shard_index
        if self.shard_index is not None and not 0 <= self.shard_index < self.num_shards:
            raise ValueError("shard_index must satisfy 0 <= shard_index < num_shards")
        self.collective = collective
        self.rank_local = rank_local
        self.max_grad_norm = None if max_grad_norm is None else float(max_grad_norm)
        self.decoupled_weight_decay = bool(decoupled_weight_decay)
        self.skip_nonfinite = bool(skip_nonfinite)
        self.sync_parameters = bool(sync_parameters)
        self.foreach = bool(foreach)
        self.step_dtype = step_dtype
        self.local_params_only = bool(local_params_only)
        if self.local_params_only and not rank_local:
            raise ValueError("local_params_only requires rank-local mode")
        if self.local_params_only and self.sync_parameters:
            raise ValueError("sync_parameters is incompatible with local_params_only")

        param_list = [entry.param for entry in entries]
        if rank_local and self.local_params_only:
            shards = [[] for _ in range(self.num_shards)]
            shards[self.shard_index] = list(range(len(entries)))  # type: ignore[index]
        else:
            shards = assign_parameter_shards(
                param_list, self.num_shards, shard_strategy
            )
        self._shards = shards
        self._local_index_set = set(
            shards[self.shard_index]
            if rank_local and self.shard_index is not None
            else range(len(entries))
        )
        self._shard_indices = (
            shards[self.shard_index] if rank_local and self.shard_index is not None else []
        )
        self._owner = {
            param_index: shard
            for shard, indices in enumerate(shards)
            for param_index in indices
        }
        self.last_skip = False
        self.last_found_inf = False
        self.last_grad_norm: Optional[float] = None
        self.attempted_steps = 0
        self.applied_steps = 0

    @property
    def skipped(self) -> bool:
        """Whether the most recent step was skipped for a non-finite gradient."""

        return self.last_skip

    # ------------------------------------------------------------------
    # Parameter-group/state plumbing
    # ------------------------------------------------------------------
    @staticmethod
    def _normalize_param_groups(
        params: Iterable[torch.Tensor] | Iterable[Mapping],
        defaults: Mapping[str, object],
    ) -> list[dict]:
        if isinstance(params, torch.Tensor):
            raw = [params]
        else:
            raw = list(params)
        if not raw:
            raise ValueError("optimizer got an empty parameter list")

        if isinstance(raw[0], MappingABC):
            groups = []
            for supplied in raw:
                supplied = dict(supplied)  # type: ignore[arg-type]
                if "params" not in supplied:
                    raise ValueError("each parameter group must contain 'params'")
                group = {
                    "lr": float(supplied.get("lr", defaults["lr"])),
                    "betas": tuple(  # type: ignore[arg-type]
                        supplied.get("betas", defaults["betas"])
                    ),
                    "eps": float(supplied.get("eps", defaults["eps"])),
                    "weight_decay": float(
                        supplied.get("weight_decay", defaults["weight_decay"])
                    ),
                }
                group["params"] = list(supplied["params"])
                groups.append(group)
        else:
            groups = [{"params": raw, **defaults}]

        for group in groups:
            if not group["params"]:
                raise ValueError("optimizer parameter group is empty")
            beta1, beta2 = group["betas"]
            if not (0.0 <= beta1 < 1.0 and 0.0 <= beta2 < 1.0):
                raise ValueError("betas must satisfy 0 <= beta < 1")
            if group["eps"] < 0:
                raise ValueError("eps must be non-negative")
            if group["lr"] < 0:
                raise ValueError("lr must be non-negative")
            if group["weight_decay"] < 0:
                raise ValueError("weight_decay must be non-negative")
        return groups

    def _iter_all_params(self) -> Iterator[torch.Tensor]:
        for entry in self._entries:
            yield entry.param

    def _is_active(self, param: torch.Tensor) -> bool:
        # Frozen parameters (requires_grad=False) are excluded even if a stale
        # gradient happens to be present.  A parameter without a gradient is
        # simply idle for this step.
        return bool(param.requires_grad) and param.grad is not None

    def _ensure_state(self, param: torch.Tensor) -> dict:
        state = self.state[param]
        if "exp_avg" not in state:
            state["step"] = torch.zeros((), dtype=self.step_dtype)
            state["exp_avg"] = torch.zeros_like(
                param, memory_format=torch.preserve_format
            )
            state["exp_avg_sq"] = torch.zeros_like(
                param, memory_format=torch.preserve_format
            )
        return state

    def zero_grad(self, set_to_none: bool = True) -> None:
        """Clear gradients for every parameter known to the optimizer."""

        for param in self._iter_all_params():
            if param.grad is None:
                continue
            if set_to_none:
                param.grad = None
            else:
                param.grad.detach_()
                param.grad.zero_()

    def reshard(self, num_shards: int, shard_strategy: str = "round_robin") -> None:
        """Change the parallel degree of an orchestrated local optimizer.

        State is keyed by parameter, not by shard, so it survives a reshard
        without being copied through a full-model gather.  Rank-local
        optimizers cannot be resharded this way; save/load a state dict in a
        new process group instead.
        """

        if self.rank_local:
            raise RuntimeError("reshard() is only available in orchestrated local mode")
        if num_shards < 1:
            raise ValueError("num_shards must be >= 1")
        param_list = [entry.param for entry in self._entries]
        shards = assign_parameter_shards(param_list, num_shards, shard_strategy)
        self.num_shards = int(num_shards)
        self._shards = shards
        self._owner = {
            param_index: shard
            for shard, indices in enumerate(shards)
            for param_index in indices
        }

    # ------------------------------------------------------------------
    # Gradient preprocessing
    # ------------------------------------------------------------------
    def _grad_buckets(self, indices: Sequence[int]) -> dict[torch.dtype, list[torch.Tensor]]:
        buckets: dict[torch.dtype, list[torch.Tensor]] = {}
        for index in indices:
            param = self._entries[index].param
            if not self._is_active(param):
                continue
            buckets.setdefault(param.dtype, []).append(param.grad)  # type: ignore[arg-type]
        return buckets

    def _unscale_gradients(self, scale: float) -> None:
        """Divide active gradients by a loss scale, in place."""

        if scale == 1.0:
            return
        indices = (
            self._shard_indices
            if self.rank_local
            else list(range(len(self._entries)))
        )
        inverse = 1.0 / float(scale)
        for dtype, grads in self._grad_buckets(indices).items():
            if self.foreach and _foreach_supported(dtype):
                torch._foreach_mul_(grads, inverse)
            else:
                for grad in grads:
                    grad.mul_(inverse)

    def _local_stats(self, indices: Sequence[int]) -> tuple[bool, float]:
        finite = True
        squared_norm = 0.0
        for index in indices:
            param = self._entries[index].param
            if not self._is_active(param):
                continue
            grad = param.grad
            assert grad is not None
            if not bool(torch.isfinite(grad).all().item()):
                finite = False
                # A non-finite value makes the norm unusable.  The global
                # finite reduction will force every shard to skip.
                continue
            squared_norm += _squared_norm(grad)
        return finite, squared_norm

    def _reduce_stats(
        self, local_finite: bool, local_squared_norm: float
    ) -> tuple[bool, float]:
        if not self.rank_local:
            return local_finite, local_squared_norm

        include_norm = self.max_grad_norm is not None
        values = [0.0 if local_finite else 1.0]
        if include_norm:
            values.append(local_squared_norm)
        stats = torch.tensor(values, dtype=torch.float64)
        self.collective.all_reduce_sum_(stats)
        found_inf = bool(stats[0].item() > 0.5)
        squared_norm = float(stats[1].item()) if include_norm else 0.0
        return (not found_inf), squared_norm

    def _broadcast_owned_parameters(self) -> None:
        """Broadcast each owner's updated parameter to replicated replicas."""

        if self.collective.world_size <= 1:
            return
        for entry in self._entries:
            owner = self._owner[entry.index]
            self.collective.broadcast_(entry.param.data, src=owner)

    # ------------------------------------------------------------------
    # Update kernels
    # ------------------------------------------------------------------
    def _apply_indices(self, indices: Sequence[int], clip_coef: float) -> None:
        active_entries = [
            self._entries[index]
            for index in indices
            if self._is_active(self._entries[index].param)
        ]
        if not active_entries:
            return

        buckets: dict[tuple[torch.dtype, int], list[_Entry]] = {}
        for entry in active_entries:
            buckets.setdefault((entry.param.dtype, entry.group_index), []).append(entry)

        for (dtype, group_index), entries in buckets.items():
            group = self.param_groups[group_index]
            lr = float(group["lr"])
            beta1, beta2 = (float(v) for v in group["betas"])
            eps = float(group["eps"])
            weight_decay = float(group["weight_decay"])

            params = [entry.param for entry in entries]
            grads = [entry.param.grad for entry in entries]
            if any(grad is None for grad in grads):  # pragma: no cover - defensive
                raise RuntimeError("active parameter lost its gradient during step")

            use_foreach = self.foreach and _foreach_supported(dtype)

            if clip_coef != 1.0:
                if use_foreach:
                    torch._foreach_mul_(grads, clip_coef)
                else:
                    for grad in grads:
                        grad.mul_(clip_coef)

            if weight_decay != 0.0:
                if self.decoupled_weight_decay:
                    decay = 1.0 - lr * weight_decay
                    if use_foreach:
                        torch._foreach_mul_(params, decay)
                    else:
                        for param in params:
                            param.mul_(decay)
                else:
                    if use_foreach:
                        torch._foreach_add_(grads, params, alpha=weight_decay)
                    else:
                        for param, grad in zip(params, grads):
                            grad.add_(param, alpha=weight_decay)

            states = [self._ensure_state(param) for param in params]
            steps = [state["step"] for state in states]
            exp_avgs = [state["exp_avg"] for state in states]
            exp_avg_sqs = [state["exp_avg_sq"] for state in states]

            if use_foreach:
                torch._foreach_add_(steps, 1.0)
                step_values = torch.stack(steps).to(torch.float64)
                beta1_tensor = torch.tensor(beta1, dtype=torch.float64)
                beta2_tensor = torch.tensor(beta2, dtype=torch.float64)
                bias_correction1 = 1.0 - torch.pow(beta1_tensor, step_values)
                bias_correction2 = 1.0 - torch.pow(beta2_tensor, step_values)
                step_sizes = (-lr / bias_correction1).tolist()
                bias_correction2_sqrt = torch.sqrt(bias_correction2).tolist()

                torch._foreach_mul_(exp_avgs, beta1)
                torch._foreach_add_(exp_avgs, grads, alpha=1.0 - beta1)
                torch._foreach_mul_(exp_avg_sqs, beta2)
                torch._foreach_addcmul_(
                    exp_avg_sqs, grads, grads, value=1.0 - beta2
                )
                denom = torch._foreach_sqrt(exp_avg_sqs)
                torch._foreach_div_(denom, bias_correction2_sqrt)
                torch._foreach_add_(denom, eps)
                torch._foreach_addcdiv_(params, exp_avgs, denom, step_sizes)
            else:
                for param, grad, state, exp_avg, exp_avg_sq in zip(
                    params, grads, states, exp_avgs, exp_avg_sqs
                ):
                    state["step"].add_(1.0)
                    step = float(state["step"].item())
                    bias_correction1 = 1.0 - beta1**step
                    bias_correction2 = 1.0 - beta2**step
                    exp_avg.mul_(beta1).add_(grad, alpha=1.0 - beta1)
                    exp_avg_sq.mul_(beta2).addcmul_(
                        grad, grad, value=1.0 - beta2
                    )
                    denom = exp_avg_sq.sqrt().div_(math.sqrt(bias_correction2))
                    denom.add_(eps)
                    param.addcdiv_(
                        exp_avg, denom, value=-lr / bias_correction1
                    )

    # ------------------------------------------------------------------
    # Stepping
    # ------------------------------------------------------------------
    def _prepare_step(self) -> None:
        self.last_skip = False
        self.last_found_inf = False
        self.last_grad_norm = None
        self.attempted_steps += 1

    def _finish_step(
        self,
        found_inf: bool,
        squared_norm: float,
        update_indices: Sequence[Sequence[int]],
    ) -> None:
        self.last_found_inf = bool(found_inf)
        if found_inf and self.skip_nonfinite:
            self.last_skip = True
            return

        clip_coef = 1.0
        if self.max_grad_norm is not None:
            if math.isfinite(squared_norm):
                total_norm = math.sqrt(max(squared_norm, 0.0))
                self.last_grad_norm = total_norm
                clip_coef = min(1.0, self.max_grad_norm / (total_norm + 1e-6))
            else:
                # Only reachable when skip_nonfinite=False.  Preserve the
                # non-finite gradients so the caller can diagnose them.
                self.last_grad_norm = float("inf")

        for indices in update_indices:
            self._apply_indices(indices, clip_coef)
        self.applied_steps += 1
        self.last_skip = False

    def _step_orchestrated(self) -> None:
        found_inf = False
        squared_norm = 0.0
        for indices in self._shards:
            local_finite, local_squared_norm = self._local_stats(indices)
            found_inf = found_inf or (not local_finite)
            if not found_inf:
                squared_norm += local_squared_norm
        # If a non-finite value appears late, earlier shards' norm is unused.
        if found_inf:
            squared_norm = float("nan")
        self._finish_step(found_inf, squared_norm, self._shards)

    def _step_rank_local(self) -> None:
        local_finite, local_squared_norm = self._local_stats(self._shard_indices)
        finite_global, squared_norm = self._reduce_stats(
            local_finite, local_squared_norm
        )
        self._finish_step(
            not finite_global, squared_norm, [self._shard_indices]
        )
        if self.sync_parameters and not self.last_skip:
            self._broadcast_owned_parameters()

    def step(self, closure=None):
        """Perform one optimizer step.

        Returns the closure loss when a closure is supplied (standard
        optimizer convention).  Use :attr:`last_skip` to inspect whether a
        non-finite gradient caused the step to be skipped.
        """

        loss = None
        if closure is not None:
            with torch.enable_grad():
                loss = closure()

        with torch.no_grad():
            self._prepare_step()
            if self.rank_local:
                self._step_rank_local()
            else:
                self._step_orchestrated()
        return loss

    # ------------------------------------------------------------------
    # State serialization / resharding
    # ------------------------------------------------------------------
    def state_dict(self) -> dict:
        state = {}
        for entry in self._entries:
            param_state = self.state.get(entry.param)
            if not param_state:
                continue
            state[entry.index] = {
                key: value.detach().clone()
                if isinstance(value, torch.Tensor)
                else value
                for key, value in param_state.items()
            }

        param_groups = []
        for group_index, group in enumerate(self.param_groups):
            indices = [
                entry.index
                for entry in self._entries
                if entry.group_index == group_index
            ]
            param_groups.append(
                {
                    "lr": group["lr"],
                    "betas": tuple(group["betas"]),
                    "eps": group["eps"],
                    "weight_decay": group["weight_decay"],
                    "params": indices,
                }
            )
        return {
            "state": state,
            "param_groups": param_groups,
            "num_shards": self.num_shards,
        }

    def load_state_dict(self, state_dict: Mapping, restore_param_groups: bool = True) -> None:
        """Load state keyed by stable global parameter index.

        Because keys are global parameter indices rather than shard-local
        indices, the same dictionary can be loaded into an optimizer with a
        different ``num_shards``.
        """

        state = state_dict.get("state", {})
        self.state.clear()
        for raw_index, param_state in state.items():
            index = int(raw_index)
            if not 0 <= index < len(self._entries):
                raise ValueError(f"state index {index} is outside the parameter list")
            if self.rank_local and index not in self._local_index_set:
                continue
            param = self._entries[index].param
            target = self.state[param]
            for key, value in param_state.items():
                if key == "step" and not isinstance(value, torch.Tensor):
                    value = torch.tensor(float(value), dtype=self.step_dtype)
                elif isinstance(value, torch.Tensor):
                    value = value.detach().clone()
                    if key == "step":
                        value = value.to(dtype=self.step_dtype)
                    elif value.shape != param.shape:
                        raise ValueError(
                            f"state '{key}' shape {tuple(value.shape)} does not "
                            f"match parameter shape {tuple(param.shape)}"
                        )
                target[key] = value

        if restore_param_groups:
            groups = state_dict.get("param_groups", [])
            if groups and len(groups) != len(self.param_groups):
                raise ValueError("param_groups length does not match the optimizer")
            for group, saved in zip(self.param_groups, groups):
                for key in ("lr", "betas", "eps", "weight_decay"):
                    if key in saved:
                        group[key] = saved[key]

    # ------------------------------------------------------------------
    # Diagnostics
    # ------------------------------------------------------------------
    def shard_state_nbytes(self) -> list[int]:
        """Bytes of moment/step state owned by each shard."""

        result = [0] * self.num_shards
        for entry in self._entries:
            param_state = self.state.get(entry.param)
            if not param_state:
                continue
            size = sum(
                value.numel() * value.element_size()
                for value in param_state.values()
                if isinstance(value, torch.Tensor)
            )
            result[self._owner[entry.index]] += size
        return result

    def max_shard_state_nbytes(self) -> int:
        """Peak state footprint of any single shard, in bytes."""

        return max(self.shard_state_nbytes(), default=0)


# A descriptive alias for code that prefers the distributed name.
DistributedShardedAdamW = ShardedAdamW
