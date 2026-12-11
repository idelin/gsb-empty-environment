"""Small distributed helpers used by :mod:`distributed_moco`.

The helpers deliberately depend only on PyTorch.  ``torch.distributed`` is
optional: a process-local replica group is provided for tests and for CPU
experiments where all replicas live in one interpreter.
"""

from __future__ import annotations

import weakref
from typing import Any, Dict, List, Optional, Sequence, Tuple

import torch


def distributed_ready(process_group: Any = None) -> bool:
    """Return whether the default process group is usable.

    ``process_group=None`` means the default group.  Supplying a group while
    ``torch.distributed`` is not initialized is treated as "not ready".
    """

    dist = getattr(torch, "distributed", None)
    return bool(
        dist is not None
        and dist.is_available()
        and dist.is_initialized()
    )


def process_group_info(process_group: Any = None) -> Tuple[int, int]:
    """Return ``(rank, world_size)`` for a process group."""

    if not distributed_ready(process_group):
        return 0, 1
    dist = torch.distributed
    return int(dist.get_rank(process_group)), int(dist.get_world_size(process_group))


def _all_gather_sizes(local_size: int, process_group: Any, device: torch.device) -> List[int]:
    dist = torch.distributed
    world_size = int(dist.get_world_size(process_group))
    size_tensor = torch.tensor([int(local_size)], dtype=torch.long, device=device)
    gathered = [torch.zeros_like(size_tensor) for _ in range(world_size)]
    dist.all_gather(gathered, size_tensor, group=process_group)
    return [int(item.item()) for item in gathered]


def _offsets(sizes: Sequence[int]) -> List[int]:
    result: List[int] = []
    running = 0
    for size in sizes:
        result.append(running)
        running += int(size)
    return result


def all_gather_ordered(
    tensor: torch.Tensor,
    process_group: Any = None,
) -> Tuple[torch.Tensor, List[int]]:
    """Gather a ``[N, D]`` tensor in rank order.

    Unlike ``torch.distributed.all_gather`` this supports different ``N`` on
    every rank, including zero.  The returned sizes are in rank order and the
    concatenated tensor uses exactly that order.
    """

    if tensor.ndim != 2:
        raise ValueError("all_gather_ordered expects a 2-D tensor")
    if not distributed_ready(process_group):
        return tensor, [int(tensor.shape[0])]

    sizes = _all_gather_sizes(int(tensor.shape[0]), process_group, tensor.device)
    max_size = max(sizes) if sizes else 0
    dim = int(tensor.shape[1])
    if max_size == 0:
        return tensor.new_zeros((0, dim)), sizes
    padded = tensor.new_zeros((max_size, dim))
    if tensor.shape[0]:
        padded[: tensor.shape[0]].copy_(tensor)

    world_size = len(sizes)
    gathered = [torch.empty_like(padded) for _ in range(world_size)]
    torch.distributed.all_gather(gathered, padded, group=process_group)
    pieces = [item[:size] for item, size in zip(gathered, sizes) if size]
    if not pieces:
        return tensor.new_zeros((0, dim)), sizes
    return torch.cat(pieces, dim=0), sizes


def collect_global_tail(
    tensor: torch.Tensor,
    capacity: int,
    process_group: Any = None,
) -> Tuple[torch.Tensor, int, List[int]]:
    """Collect only the last ``capacity`` rows of a rank-ordered global batch.

    Sizes are exchanged first, so a rank never has to materialize a remote
    batch prefix that cannot survive the fixed-size queue.  The returned
    tensor has ``min(total, capacity)`` rows, ordered oldest to newest.
    """

    if tensor.ndim != 2:
        raise ValueError("collect_global_tail expects a 2-D tensor")
    if not distributed_ready(process_group):
        total = int(tensor.shape[0])
        start = max(0, total - int(capacity))
        return tensor[start:], total, [total]

    sizes = _all_gather_sizes(int(tensor.shape[0]), process_group, tensor.device)
    total = int(sum(sizes))
    start = max(0, total - int(capacity))
    offsets = _offsets(sizes)
    wanted: List[int] = []
    for offset, size in zip(offsets, sizes):
        lo = max(start, offset)
        hi = offset + size
        wanted.append(max(0, hi - lo))

    max_wanted = max(wanted) if wanted else 0
    dim = int(tensor.shape[1])
    if max_wanted == 0:
        return tensor.new_zeros((0, dim)), total, sizes

    local_offset = offsets[int(torch.distributed.get_rank(process_group))]
    local_wanted = wanted[int(torch.distributed.get_rank(process_group))]
    local_lo = max(start, local_offset)
    local_hi = local_lo + local_wanted
    padded = tensor.new_zeros((max_wanted, dim))
    if local_wanted:
        padded[:local_wanted].copy_(tensor[local_lo - local_offset : local_hi - local_offset])

    gathered = [torch.empty_like(padded) for _ in range(len(sizes))]
    torch.distributed.all_gather(gathered, padded, group=process_group)
    pieces = [item[:size] for item, size in zip(gathered, wanted) if size]
    if not pieces:
        return tensor.new_zeros((0, dim)), total, sizes
    return torch.cat(pieces, dim=0), total, sizes


def _unwrap_module(module: torch.nn.Module) -> torch.nn.Module:
    seen = set()
    current = module
    while hasattr(current, "module") and isinstance(current.module, torch.nn.Module):
        if id(current) in seen:
            break
        seen.add(id(current))
        current = current.module
    return current


def trainable_parameters(module: torch.nn.Module) -> List[torch.nn.Parameter]:
    return [
        parameter
        for parameter in _unwrap_module(module).parameters()
        if parameter.requires_grad
    ]


def all_reduce_gradients(
    module: torch.nn.Module,
    *,
    process_group: Any = None,
    average: bool = True,
) -> None:
    """Sum (or average) finite gradients of trainable parameters.

    This mirrors DDP's default gradient averaging when ``average=True``.
    It is a no-op when distributed mode is not active.
    """

    if not distributed_ready(process_group):
        return
    dist = torch.distributed
    world_size = int(dist.get_world_size(process_group))
    for parameter in trainable_parameters(module):
        if parameter.grad is None:
            parameter.grad = torch.zeros_like(parameter)
        dist.all_reduce(parameter.grad, op=dist.ReduceOp.SUM, group=process_group)
        if average:
            parameter.grad.div_(world_size)


def average_gradients(
    modules: Sequence[torch.nn.Module],
    *,
    average: bool = True,
) -> None:
    """Reduce gradients across models held in one interpreter.

    This is useful for deterministic CPU equivalence tests and mirrors
    :func:`all_reduce_gradients`: missing gradients are treated as zero.
    """

    if not modules:
        return
    parameter_lists = [trainable_parameters(module) for module in modules]
    first = parameter_lists[0]
    for parameters in parameter_lists[1:]:
        if len(parameters) != len(first):
            raise ValueError("all models must have the same number of trainable parameters")
        for left, right in zip(first, parameters):
            if left.shape != right.shape:
                raise ValueError("all models must have matching parameter shapes")

    scale = float(len(modules)) if average else 1.0
    for index, reference in enumerate(first):
        reduced = torch.zeros_like(reference)
        for parameters in parameter_lists:
            grad = parameters[index].grad
            if grad is not None:
                reduced.add_(grad)
        reduced.div_(scale)
        for parameters in parameter_lists:
            parameters[index].grad = reduced.clone()


class InProcessReplicaGroup:
    """Synchronous replica group for CPU tests in a single interpreter.

    Calls are staged until every rank has called the same collective.  The
    first ``world_size - 1`` calls therefore return before their local state is
    updated; after the last call every registered replica observes the same
    global queue transition.
    """

    def __init__(self, world_size: int):
        world_size = int(world_size)
        if world_size < 1:
            raise ValueError("world_size must be positive")
        self.world_size = world_size
        self._queues: Dict[int, weakref.ReferenceType[Any]] = {}
        self._queue_staged: Optional[List[Optional[torch.Tensor]]] = None
        self._queue_total = 0
        self._grad_staged: Optional[List[Optional[Tuple[Any, List[Any], List[Any]]]]] = None
        self._train_staged: Optional[List[Optional[Tuple[Any, ...]]]] = None
        self._auto_train_staged: Optional[List[Optional[Tuple[Any, ...]]]] = None
        self.steps = 0
        self.gradient_steps = 0
        self.training_steps = 0
        self.auto_training_steps = 0
        self.last_training_losses: Optional[List[torch.Tensor]] = None
        self.sealed = False

    @property
    def accepting_queues(self) -> bool:
        return not self.sealed and len(self.live_queues) < self.world_size

    @property
    def live_queues(self) -> List[Any]:
        live: List[Any] = []
        dead: List[int] = []
        for rank, reference in self._queues.items():
            queue = reference()
            if queue is None:
                dead.append(rank)
            else:
                live.append(queue)
        for rank in dead:
            self._queues.pop(rank, None)
        return live

    def register(self, queue: Any, rank: int) -> None:
        rank = int(rank)
        if not 0 <= rank < self.world_size:
            raise ValueError("rank outside replica group")
        existing = self._queues.get(rank)
        if existing is not None:
            current = existing()
            if current is not None and current is not queue:
                raise ValueError(f"rank {rank} already has a registered queue")
        self._queues[rank] = weakref.ref(queue)
        capacity = int(queue.capacity)
        feature_dim = int(queue.dim)
        dtype = queue.queue.dtype
        device = queue.queue.device
        for other in self.live_queues:
            if int(other.capacity) != capacity or int(other.dim) != feature_dim:
                raise ValueError("all replica queues must have the same capacity and feature dimension")
            if other.queue.dtype != dtype or other.queue.device != device:
                raise ValueError("all replica queues must use the same dtype and device")

    def next_free_rank(self) -> int:
        live_ranks = {
            rank for rank, reference in self._queues.items() if reference() is not None
        }
        for rank in range(self.world_size):
            if rank not in live_ranks:
                return rank
        raise RuntimeError("replica group already has queues at every rank")

    def submit_enqueue(self, queue: Any, rank: int, keys: torch.Tensor) -> None:
        rank = int(rank)
        if not 0 <= rank < self.world_size:
            raise ValueError("rank outside replica group")
        registration = self._queues.get(rank)
        if registration is None or registration() is not queue:
            raise ValueError("queue is not registered with this replica group")
        if self._queue_staged is None:
            self._queue_staged = [None] * self.world_size
        if self._queue_staged[rank] is not None:
            raise RuntimeError(f"rank {rank} submitted two queue updates for one global step")
        self._queue_staged[rank] = keys.clone()
        if any(item is None for item in self._queue_staged):
            return

        staged = [item for item in self._queue_staged if item is not None]
        total = int(sum(int(item.shape[0]) for item in staged))
        start = max(0, total - int(queue.capacity))
        pieces: List[torch.Tensor] = []
        offset = 0
        for item in staged:
            size = int(item.shape[0])
            lo = max(start, offset)
            hi = offset + size
            if hi > lo:
                pieces.append(item[lo - offset : hi - offset])
            offset += size
        if pieces:
            tail = torch.cat(pieces, dim=0)
        else:
            tail = queue.queue.new_zeros((0, queue.dim))

        live = self.live_queues
        if len(live) != self.world_size:
            raise RuntimeError("all replica queues must stay alive for a global step")
        states = {(int(item.ptr), int(item.count)) for item in live}
        if len(states) != 1:
            raise RuntimeError("replica queues have diverged before enqueue")
        for item in live:
            item._apply_global_step(tail, total)

        self.steps += 1
        self._queue_staged = None
        self.sealed = True

    def submit_gradients(
        self,
        module: torch.nn.Module,
        rank: int,
        *,
        average: bool = True,
    ) -> None:
        """Stage one replica's gradients and reduce after the last replica."""

        rank = int(rank)
        if not 0 <= rank < self.world_size:
            raise ValueError("rank outside replica group")
        if self._grad_staged is None:
            self._grad_staged = [None] * self.world_size
        if self._grad_staged[rank] is not None:
            raise RuntimeError(f"rank {rank} submitted gradients twice for one global step")

        parameters = trainable_parameters(module)
        gradients = [
            None if parameter.grad is None else parameter.grad.detach().clone()
            for parameter in parameters
        ]
        self._grad_staged[rank] = (module, parameters, gradients)
        if any(item is None for item in self._grad_staged):
            return

        staged = [item for item in self._grad_staged if item is not None]
        first_parameters = staged[0][1]
        for _, parameters, _ in staged[1:]:
            if len(parameters) != len(first_parameters):
                raise ValueError("all replicas must have the same trainable parameters")
            for left, right in zip(first_parameters, parameters):
                if left.shape != right.shape:
                    raise ValueError("all replicas must have matching parameter shapes")

        scale = float(self.world_size) if average else 1.0
        for index, reference in enumerate(first_parameters):
            reduced = torch.zeros_like(reference)
            for _, parameters, gradients in staged:
                grad = gradients[index]
                if grad is not None:
                    reduced.add_(grad)
            reduced.div_(scale)
            for _, parameters, _ in staged:
                parameters[index].grad = reduced.clone()

        self.gradient_steps += 1
        self._grad_staged = None

    def submit_training_step(
        self,
        model: Any,
        optimizer: Any,
        rank: int,
        keys: torch.Tensor,
        *,
        average: bool = True,
        update_momentum: bool = True,
        enqueue: bool = True,
    ) -> None:
        """Stage a complete training step until every rank has backpropagated.

        The last caller reduces gradients, steps every supplied optimizer,
        performs one EMA per model, and performs one global queue update.
        """

        rank = int(rank)
        if not 0 <= rank < self.world_size:
            raise ValueError("rank outside replica group")
        if self._train_staged is None:
            self._train_staged = [None] * self.world_size
        if self._train_staged[rank] is not None:
            raise RuntimeError(f"rank {rank} submitted two training steps")
        self._train_staged[rank] = (
            model,
            optimizer,
            keys.clone(),
            bool(average),
            bool(update_momentum),
            bool(enqueue),
        )
        if any(item is None for item in self._train_staged):
            return

        staged = [item for item in self._train_staged if item is not None]
        flags = {(item[3], item[4], item[5]) for item in staged}
        if len(flags) != 1:
            raise RuntimeError("all replicas must use the same training-step flags")
        average, update_momentum, enqueue = flags.pop()

        parameter_lists = [trainable_parameters(item[0].online_encoder) for item in staged]
        first = parameter_lists[0]
        for parameters in parameter_lists[1:]:
            if len(parameters) != len(first):
                raise ValueError("all replicas must have the same trainable parameters")
            for left, right in zip(first, parameters):
                if left.shape != right.shape:
                    raise ValueError("all replicas must have matching parameter shapes")

        scale = float(self.world_size) if average else 1.0
        for index, reference in enumerate(first):
            reduced = torch.zeros_like(reference)
            for parameters in parameter_lists:
                grad = parameters[index].grad
                if grad is not None:
                    reduced.add_(grad)
            reduced.div_(scale)
            for parameters in parameter_lists:
                parameters[index].grad = reduced.clone()

        for model, optimizer, _, _, _, _ in staged:
            if optimizer is not None:
                optimizer.step()
        if update_momentum:
            for model, _, _, _, _, _ in staged:
                model.update_momentum()
        if enqueue:
            for model, _, keys, _, _, _ in staged:
                model.update_queue(keys)

        self.training_steps += 1
        self._train_staged = None

    def submit_auto_training_step(
        self,
        model: Any,
        optimizer: Any,
        rank: int,
        queries: torch.Tensor,
        keys: torch.Tensor,
        *,
        average: bool = True,
        update_momentum: bool = True,
        enqueue: bool = True,
    ) -> bool:
        """Two-phase in-process training when global keys are not supplied.

        Returns ``False`` until the last rank arrives.  The last caller builds
        the rank-ordered global key batch, backpropagates every replica loss,
        reduces gradients, steps all optimizers, performs one EMA per model,
        and performs one global queue update.
        """

        rank = int(rank)
        if not 0 <= rank < self.world_size:
            raise ValueError("rank outside replica group")
        if self._auto_train_staged is None:
            self._auto_train_staged = [None] * self.world_size
        if self._auto_train_staged[rank] is not None:
            raise RuntimeError(f"rank {rank} submitted two auto training steps")
        self._auto_train_staged[rank] = (
            model,
            optimizer,
            queries,
            keys,
            bool(average),
            bool(update_momentum),
            bool(enqueue),
        )
        if any(item is None for item in self._auto_train_staged):
            return False

        staged = [item for item in self._auto_train_staged if item is not None]
        flags = {(item[4], item[5], item[6]) for item in staged}
        if len(flags) != 1:
            raise RuntimeError("all replicas must use the same training-step flags")
        average, update_momentum, enqueue = flags.pop()

        sizes = [int(item[3].shape[0]) for item in staged]
        nonempty_keys = [item[3] for item in staged if int(item[3].shape[0])]
        if nonempty_keys:
            keys_global = torch.cat(nonempty_keys, dim=0)
        else:
            keys_global = staged[0][3].new_zeros((0, staged[0][3].shape[1]))
        offsets = _offsets(sizes)

        for model, _, _, _, _, _, _ in staged:
            for parameter in trainable_parameters(model.online_encoder):
                parameter.grad = None

        losses: List[torch.Tensor] = []
        for index, (model, _, queries, keys, _, _, _) in enumerate(staged):
            loss = model.contrastive_loss(
                queries,
                keys,
                keys_global=keys_global,
                global_sizes=sizes,
                local_offset=offsets[index],
            )
            if int(queries.shape[0]) == 0:
                loss = loss + model._empty_loss()
            loss.backward()
            losses.append(loss.detach())

        parameter_lists = [trainable_parameters(item[0].online_encoder) for item in staged]
        first = parameter_lists[0]
        for parameters in parameter_lists[1:]:
            if len(parameters) != len(first):
                raise ValueError("all replicas must have the same trainable parameters")
            for left, right in zip(first, parameters):
                if left.shape != right.shape:
                    raise ValueError("all replicas must have matching parameter shapes")

        scale = float(self.world_size) if average else 1.0
        for index, reference in enumerate(first):
            reduced = torch.zeros_like(reference)
            for parameters in parameter_lists:
                grad = parameters[index].grad
                if grad is not None:
                    reduced.add_(grad)
            reduced.div_(scale)
            for parameters in parameter_lists:
                parameters[index].grad = reduced.clone()

        for model, optimizer, _, _, _, _, _ in staged:
            if optimizer is not None:
                optimizer.step()
        if update_momentum:
            for model, _, _, _, _, _, _ in staged:
                model.update_momentum()
        if enqueue:
            for model, _, _, keys, _, _, _ in staged:
                model.update_queue(keys)

        self.last_training_losses = losses
        self.auto_training_steps += 1
        self._auto_train_staged = None
        return True


_AUTO_GROUPS: Dict[Tuple[Any, ...], List[weakref.ReferenceType[Any]]] = {}


def acquire_in_process_group(
    world_size: int,
    capacity: int,
    feature_dim: int,
    dtype: torch.dtype,
    device: torch.device,
    group_key: Any = None,
) -> InProcessReplicaGroup:
    """Find a partially filled auto group, or create a new one.

    A group is sealed after its first completed queue step.  This prevents a
    later, independent test/scenario from accidentally joining an old group.
    """

    key = (int(world_size), int(capacity), int(feature_dim), str(dtype), str(device), group_key)
    candidates = _AUTO_GROUPS.setdefault(key, [])
    alive: List[weakref.ReferenceType[Any]] = []
    selected: Optional[InProcessReplicaGroup] = None
    for reference in candidates:
        group = reference()
        if group is None:
            continue
        alive.append(reference)
        if selected is None and group.accepting_queues:
            selected = group
    _AUTO_GROUPS[key] = alive
    if selected is None:
        selected = InProcessReplicaGroup(world_size)
        _AUTO_GROUPS[key].append(weakref.ref(selected))
    return selected
