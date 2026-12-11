"""Core autograd and statistics for masked spatial normalization.

The public functions in this module intentionally operate on a *flat* list of
local shards.  A shard may be a normal training microbatch or a replica's local
batch; the statistics are always formed over every valid pixel in every shard.
No shard is concatenated with another shard and no per-replica tensor is kept
for the purpose of computing global statistics.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any, Callable, Iterable, List, Optional, Sequence, Tuple

import torch
from torch import Tensor


ReducerLike = Any


class AllReduceReducer:
    """Small CPU reduction adapter used by distributed callers.

    ``all_reduce`` must reduce the supplied tensor in place, or return the
    reduced tensor.  A single packed tensor is used for statistics and another
    packed tensor is used in backward, keeping collective traffic independent
    of the number of replicas or local microbatches.
    """

    def __init__(
        self,
        process_group: Any = None,
        all_reduce: Optional[Callable[[Tensor], Optional[Tensor]]] = None,
    ) -> None:
        self.process_group = process_group
        self._all_reduce = all_reduce

    def reduce(self, tensor: Tensor) -> Tensor:
        if self._all_reduce is not None:
            result = self._all_reduce(tensor)
            return tensor if result is None else result

        if self.process_group is not None:
            try:
                import torch.distributed as dist
            except ImportError as exc:  # pragma: no cover - torch always has it
                raise RuntimeError("torch.distributed is unavailable") from exc
            if not dist.is_available():
                raise RuntimeError("torch.distributed is unavailable")
            dist.all_reduce(
                tensor, op=dist.ReduceOp.SUM, group=self.process_group
            )
        return tensor


def make_reducer(
    process_group: Any = None,
    all_reduce: Optional[Callable[[Tensor], Optional[Tensor]]] = None,
) -> AllReduceReducer:
    return AllReduceReducer(process_group=process_group, all_reduce=all_reduce)


def _coerce_reducer(reducer: Optional[ReducerLike]) -> Optional[ReducerLike]:
    if reducer is None or hasattr(reducer, "reduce"):
        return reducer
    if callable(reducer):
        return AllReduceReducer(all_reduce=reducer)
    raise TypeError("reducer must provide reduce(tensor) or be callable")


@dataclass
class MaskedBatchNormStats:
    """Statistics produced by one normalization call.

    ``var`` is the population variance used to normalize activations.  Running
    variance updates use its unbiased counterpart, matching BatchNorm's
    convention.
    """

    mean: Tensor
    var: Tensor
    count: Tensor
    running_mean: Optional[Tensor] = None
    running_var: Optional[Tensor] = None

    @property
    def num_valid_pixels(self) -> Tensor:
        return self.count


@dataclass
class MaskedBatchNormResult:
    """Output plus global statistics and updated running buffers."""

    output: Any
    stats: MaskedBatchNormStats
    running_mean: Optional[Tensor] = None
    running_var: Optional[Tensor] = None

    @property
    def batch_mean(self) -> Tensor:
        return self.stats.mean

    @property
    def batch_var(self) -> Tensor:
        return self.stats.var

    @property
    def count(self) -> Tensor:
        return self.stats.count

    @property
    def mean(self) -> Tensor:
        return self.stats.mean

    @property
    def var(self) -> Tensor:
        return self.stats.var

    @property
    def outputs(self) -> Any:
        return self.output

    def __iter__(self):
        yield self.output
        yield self.running_mean
        yield self.running_var

    def __len__(self) -> int:
        return 3

    def __getitem__(self, index: Any) -> Any:
        if isinstance(index, str):
            return self.as_dict()[index]
        return (self.output, self.running_mean, self.running_var)[index]

    def as_dict(self) -> dict:
        return {
            "output": self.output,
            "running_mean": self.running_mean,
            "running_var": self.running_var,
            "mean": self.stats.mean,
            "var": self.stats.var,
            "count": self.stats.count,
        }


def _is_sequence(value: Any) -> bool:
    return isinstance(value, (list, tuple))


def flatten_masked_pairs(
    inputs: Any, masks: Any = None
) -> Tuple[List[Tensor], List[Any]]:
    """Flatten a tensor or nested list/tuple of shards and align the masks."""

    if isinstance(inputs, Tensor):
        return [inputs], [masks]

    if not _is_sequence(inputs):
        raise TypeError(
            "inputs must be a 4-D tensor or a (nested) list/tuple of tensors"
        )
    if len(inputs) == 0:
        raise ValueError("inputs must contain at least one shard")

    if masks is None:
        mask_items: Sequence[Any] = [None] * len(inputs)
    elif isinstance(masks, Tensor):
        mask_items = [masks] * len(inputs)
    elif _is_sequence(masks):
        if len(masks) != len(inputs):
            raise ValueError("inputs and masks must have matching structures")
        mask_items = masks
    else:
        raise TypeError("masks must be a tensor or a nested list/tuple")

    flat_inputs: List[Tensor] = []
    flat_masks: List[Any] = []
    for item, mask_item in zip(inputs, mask_items):
        one_inputs, one_masks = flatten_masked_pairs(item, mask_item)
        flat_inputs.extend(one_inputs)
        flat_masks.extend(one_masks)
    return flat_inputs, flat_masks


def rebuild_like(structure: Any, values: Iterable[Tensor]) -> Any:
    """Rebuild the nested output structure of ``structure`` from ``values``."""

    iterator = iter(values)

    def rebuild(node: Any) -> Any:
        if isinstance(node, Tensor):
            try:
                return next(iterator)
            except StopIteration as exc:
                raise RuntimeError("not enough normalization outputs") from exc
        if isinstance(node, (list, tuple)):
            rebuilt = [rebuild(child) for child in node]
            return tuple(rebuilt) if isinstance(node, tuple) else rebuilt
        raise TypeError("output structure must contain only tensors and sequences")

    result = rebuild(structure)
    try:
        next(iterator)
    except StopIteration:
        return result
    raise RuntimeError("too many normalization outputs")


def _coerce_mask(mask: Any, x: Tensor) -> Tensor:
    if mask is None:
        return torch.ones_like(x, dtype=torch.bool)
    if not isinstance(mask, Tensor):
        raise TypeError("each mask must be a tensor")

    mask = mask.detach()
    if mask.dtype != torch.bool:
        mask = mask != 0

    if mask.dim() == 1:
        mask = mask.reshape(1, -1, 1, 1)
    elif mask.dim() == 2:
        mask = mask.reshape(1, 1, mask.shape[0], mask.shape[1])
    elif mask.dim() == 3:
        if mask.shape[0] == x.shape[1] and mask.shape[0] != x.shape[0]:
            mask = mask.unsqueeze(0)
        else:
            mask = mask.unsqueeze(1)
    elif mask.dim() != 4:
        raise ValueError(
            "mask must have shape (N,H,W), (N,1,H,W), (C,), or (N,C,H,W)"
        )

    try:
        return torch.broadcast_to(mask, x.shape)
    except RuntimeError as exc:
        raise ValueError(
            f"mask shape {tuple(mask.shape)} is not broadcastable to "
            f"feature shape {tuple(x.shape)}"
        ) from exc


def _validate_shards(xs: Sequence[Tensor], masks: Sequence[Tensor]) -> int:
    if len(xs) != len(masks):
        raise ValueError("every input shard must have a mask")
    if len(xs) == 0:
        raise ValueError("at least one shard is required")

    first = xs[0]
    if first.dim() != 4:
        raise ValueError("feature tensors must be 4-D (N,C,H,W)")
    if not first.is_floating_point():
        raise TypeError("feature tensors must have a floating-point dtype")

    channels = first.shape[1]
    for x in xs:
        if x.dim() != 4:
            raise ValueError("feature tensors must be 4-D (N,C,H,W)")
        if x.shape[1] != channels:
            raise ValueError("all shards must have the same channel count")
        if x.dtype != first.dtype:
            raise TypeError("all feature shards must have the same dtype")
        if x.device != first.device:
            raise ValueError("all feature shards must be on the same device")
    return channels


def prepare_masked_pairs(
    inputs: Any, masks: Any = None
) -> Tuple[List[Tensor], List[Tensor], int]:
    xs, raw_masks = flatten_masked_pairs(inputs, masks)
    masks_bool = [_coerce_mask(mask, x) for x, mask in zip(xs, raw_masks)]
    channels = _validate_shards(xs, masks_bool)
    return xs, masks_bool, channels


def _reduce_group(reducer: Optional[ReducerLike], values: Sequence[Tensor]) -> List[Tensor]:
    if reducer is None or len(values) == 0:
        return list(values)
    packed = torch.stack(list(values))
    reduced = reducer.reduce(packed)
    if reduced is None:
        reduced = packed
    return [reduced[index] for index in range(len(values))]


def compute_stats_prepared(
    xs: Sequence[Tensor],
    masks: Sequence[Tensor],
    reducer: Optional[ReducerLike] = None,
) -> Tuple[Tensor, Tensor, Tensor]:
    """Compute per-channel mean/biased variance from already checked shards.

    Accumulation is performed in float64.  Variance is evaluated with a second
    centered pass instead of ``E[x^2] - E[x]^2`` to avoid cancellation when the
    feature scale is large.
    """

    if len(xs) == 0:
        raise ValueError("at least one shard is required")
    channels = xs[0].shape[1]
    device = xs[0].device
    count = torch.zeros(channels, dtype=torch.float64, device=device)
    total = torch.zeros(channels, dtype=torch.float64, device=device)

    with torch.no_grad():
        for x, mask in zip(xs, masks):
            count = count + mask.sum(dim=(0, 2, 3), dtype=torch.float64)
            zero = x.new_zeros(())
            total = total + torch.where(mask, x, zero).sum(
                dim=(0, 2, 3), dtype=torch.float64
            )

        count, total = _reduce_group(reducer, [count, total])
        safe_count = count.clamp_min(1.0)
        mean = total / safe_count

        centered = torch.zeros(channels, dtype=torch.float64, device=device)
        mean_view = mean.reshape(1, channels, 1, 1)
        for x, mask in zip(xs, masks):
            zero = x.new_zeros(())
            values = torch.where(mask, x, zero).to(torch.float64)
            delta = torch.where(
                mask,
                values - mean_view,
                torch.zeros((), dtype=torch.float64, device=device),
            )
            centered = centered + (delta * delta).sum(
                dim=(0, 2, 3), dtype=torch.float64
            )

        (centered,) = _reduce_group(reducer, [centered])
        var = centered / safe_count
        var = torch.clamp_min(var, 0.0)
    return mean, var, count


def compute_masked_stats(
    inputs: Any,
    masks: Any = None,
    *,
    process_group: Any = None,
    group: Any = None,
    world_size: Optional[int] = None,
    num_replicas: Optional[int] = None,
    all_reduce: Optional[Callable[[Tensor], Optional[Tensor]]] = None,
    reducer: Optional[ReducerLike] = None,
) -> Tuple[Tensor, Tensor, Tensor]:
    """Return ``(mean, biased_var, valid_pixel_count)`` for masked shards."""

    if process_group is None and group is not None:
        process_group = group
    if world_size is None and num_replicas is not None:
        world_size = num_replicas
    if (
        process_group is None
        and all_reduce is None
        and world_size is not None
        and int(world_size) > 1
    ):
        try:
            import torch.distributed as dist

            if dist.is_available() and dist.is_initialized():
                process_group = dist.group.WORLD
        except ImportError:
            pass
    xs, masks_bool, _ = prepare_masked_pairs(inputs, masks)
    reducer = _coerce_reducer(reducer)
    if reducer is None:
        reducer = make_reducer(process_group=process_group, all_reduce=all_reduce)
    return compute_stats_prepared(xs, masks_bool, reducer)


def _prepare_affine(
    affine: Optional[Tensor], name: str, channels: int, x: Tensor
) -> Optional[Tensor]:
    if affine is None:
        return None
    if not isinstance(affine, Tensor):
        raise TypeError(f"{name} must be a tensor")
    if affine.numel() != channels:
        raise ValueError(
            f"{name} must contain {channels} values, got {affine.numel()}"
        )
    affine = affine.reshape(channels)
    if affine.device != x.device or affine.dtype != x.dtype:
        affine = affine.to(device=x.device, dtype=x.dtype)
    return affine


class _MaskedNormFn(torch.autograd.Function):
    @staticmethod
    def forward(
        ctx,
        weight: Tensor,
        bias: Tensor,
        mean: Tensor,
        invstd: Tensor,
        count: Tensor,
        use_weight: bool,
        use_bias: bool,
        reducer: Optional[ReducerLike],
        *flat: Tensor,
    ):
        xs = flat[0::2]
        masks = flat[1::2]
        channels = xs[0].shape[1]

        weight_view = (
            weight.reshape(1, channels, 1, 1) if use_weight else None
        )
        bias_view = bias.reshape(1, channels, 1, 1) if use_bias else None
        outputs = []
        for x, mask in zip(xs, masks):
            mean_x = mean.to(device=x.device, dtype=x.dtype).reshape(
                1, channels, 1, 1
            )
            inv_x = invstd.to(device=x.device, dtype=x.dtype).reshape(
                1, channels, 1, 1
            )
            zero = x.new_zeros(())
            xhat = torch.where(mask, (x - mean_x) * inv_x, zero)
            y = xhat * weight_view if use_weight else xhat
            if use_bias:
                y = y + bias_view
            y = torch.where(mask, y, zero)
            outputs.append(y)

        ctx.save_for_backward(weight, bias, mean, invstd, count, *flat)
        ctx.use_weight = bool(use_weight)
        ctx.use_bias = bool(use_bias)
        ctx.reducer = reducer
        return tuple(outputs)

    @staticmethod
    def backward(ctx, *grad_outputs: Optional[Tensor]):
        saved = ctx.saved_tensors
        weight, bias, mean, invstd, count = saved[:5]
        flat = saved[5:]
        xs = flat[0::2]
        masks = flat[1::2]
        channels = xs[0].shape[1]

        dy_values = []
        for x, grad in zip(xs, grad_outputs):
            dy_values.append(torch.zeros_like(x) if grad is None else grad)

        sum_dxhat = torch.zeros(channels, dtype=torch.float64, device=xs[0].device)
        sum_dxhat_xhat = torch.zeros_like(sum_dxhat)
        sum_dweight = torch.zeros_like(sum_dxhat)
        sum_dbias = torch.zeros_like(sum_dxhat)

        weight_x = (
            weight.reshape(1, channels, 1, 1) if ctx.use_weight else None
        )
        mean_x = mean.to(device=xs[0].device, dtype=xs[0].dtype).reshape(
            1, channels, 1, 1
        )
        inv_x = invstd.to(device=xs[0].device, dtype=xs[0].dtype).reshape(
            1, channels, 1, 1
        )

        for x, mask, grad in zip(xs, masks, dy_values):
            zero = x.new_zeros(())
            xhat = torch.where(mask, (x - mean_x) * inv_x, zero)
            dy = torch.where(mask, grad.to(x.dtype), zero)
            dxhat = dy * weight_x if ctx.use_weight else dy
            sum_dxhat = sum_dxhat + dxhat.sum(
                dim=(0, 2, 3), dtype=torch.float64
            )
            sum_dxhat_xhat = sum_dxhat_xhat + (dxhat * xhat).sum(
                dim=(0, 2, 3), dtype=torch.float64
            )
            if ctx.use_weight:
                sum_dweight = sum_dweight + (dy * xhat).sum(
                    dim=(0, 2, 3), dtype=torch.float64
                )
            if ctx.use_bias:
                sum_dbias = sum_dbias + dy.sum(
                    dim=(0, 2, 3), dtype=torch.float64
                )

        reduced = _reduce_group(
            ctx.reducer, [sum_dxhat, sum_dxhat_xhat, sum_dweight, sum_dbias]
        )
        sum_dxhat, sum_dxhat_xhat, sum_dweight, sum_dbias = reduced

        denom_double = count.clamp_min(1.0)
        dx_values = []
        for x, mask, grad in zip(xs, masks, dy_values):
            zero = x.new_zeros(())
            xhat = torch.where(mask, (x - mean_x) * inv_x, zero)
            dy = torch.where(mask, grad.to(x.dtype), zero)
            dxhat = dy * weight_x if ctx.use_weight else dy

            denom = denom_double.to(device=x.device, dtype=x.dtype).reshape(
                1, channels, 1, 1
            )
            first = sum_dxhat.to(device=x.device, dtype=x.dtype).reshape(
                1, channels, 1, 1
            )
            second = sum_dxhat_xhat.to(device=x.device, dtype=x.dtype).reshape(
                1, channels, 1, 1
            )
            dx = inv_x * (dxhat - first / denom - xhat * (second / denom))
            dx = torch.where(mask, dx, zero)
            dx_values.append(dx)

        flat_grads: List[Optional[Tensor]] = []
        for dx in dx_values:
            flat_grads.extend([dx, None])

        dweight = (
            sum_dweight.to(device=weight.device, dtype=weight.dtype)
            if ctx.use_weight
            else None
        )
        dbias = (
            sum_dbias.to(device=bias.device, dtype=bias.dtype)
            if ctx.use_bias
            else None
        )
        return (None, None, None, None, None, None, None, None, *flat_grads)


class _MaskedEvalFn(torch.autograd.Function):
    """Evaluate with fixed statistics while reducing affine gradients."""

    @staticmethod
    def forward(
        ctx,
        weight: Tensor,
        bias: Tensor,
        mean: Tensor,
        invstd: Tensor,
        use_weight: bool,
        use_bias: bool,
        reducer: Optional[ReducerLike],
        *flat: Tensor,
    ):
        xs = flat[0::2]
        masks = flat[1::2]
        channels = xs[0].shape[1]
        weight_view = (
            weight.reshape(1, channels, 1, 1) if use_weight else None
        )
        bias_view = bias.reshape(1, channels, 1, 1) if use_bias else None

        outputs = []
        for x, mask in zip(xs, masks):
            mean_x = mean.to(device=x.device, dtype=x.dtype).reshape(
                1, channels, 1, 1
            )
            inv_x = invstd.to(device=x.device, dtype=x.dtype).reshape(
                1, channels, 1, 1
            )
            zero = x.new_zeros(())
            xhat = torch.where(mask, (x - mean_x) * inv_x, zero)
            y = xhat * weight_view if use_weight else xhat
            if use_bias:
                y = y + bias_view
            outputs.append(torch.where(mask, y, zero))

        ctx.save_for_backward(weight, bias, mean, invstd, *flat)
        ctx.use_weight = bool(use_weight)
        ctx.use_bias = bool(use_bias)
        ctx.reducer = reducer
        return tuple(outputs)

    @staticmethod
    def backward(ctx, *grad_outputs: Optional[Tensor]):
        saved = ctx.saved_tensors
        weight, bias, mean, invstd = saved[:4]
        flat = saved[4:]
        xs = flat[0::2]
        masks = flat[1::2]
        channels = xs[0].shape[1]

        weight_x = (
            weight.reshape(1, channels, 1, 1) if ctx.use_weight else None
        )
        mean_x = mean.to(device=xs[0].device, dtype=xs[0].dtype).reshape(
            1, channels, 1, 1
        )
        inv_x = invstd.to(device=xs[0].device, dtype=xs[0].dtype).reshape(
            1, channels, 1, 1
        )
        sum_dweight = torch.zeros(
            channels, dtype=torch.float64, device=xs[0].device
        )
        sum_dbias = torch.zeros_like(sum_dweight)
        dx_values = []

        for x, mask, grad in zip(xs, masks, grad_outputs):
            zero = x.new_zeros(())
            dy = (
                torch.zeros_like(x)
                if grad is None
                else torch.where(mask, grad.to(x.dtype), zero)
            )
            dxhat = dy * weight_x if ctx.use_weight else dy
            dx_values.append(torch.where(mask, inv_x * dxhat, zero))
            if ctx.use_weight:
                xhat = torch.where(mask, (x - mean_x) * inv_x, zero)
                sum_dweight = sum_dweight + (dy * xhat).sum(
                    dim=(0, 2, 3), dtype=torch.float64
                )
            if ctx.use_bias:
                sum_dbias = sum_dbias + dy.sum(
                    dim=(0, 2, 3), dtype=torch.float64
                )

        sum_dweight, sum_dbias = _reduce_group(
            ctx.reducer, [sum_dweight, sum_dbias]
        )
        flat_grads: List[Optional[Tensor]] = []
        for dx in dx_values:
            flat_grads.extend([dx, None])

        dweight = (
            sum_dweight.to(device=weight.device, dtype=weight.dtype)
            if ctx.use_weight
            else None
        )
        dbias = (
            sum_dbias.to(device=bias.device, dtype=bias.dtype)
            if ctx.use_bias
            else None
        )
        return (None, None, None, None, None, None, None, *flat_grads)


def training_forward_prepared(
    xs: Sequence[Tensor],
    masks: Sequence[Tensor],
    weight: Optional[Tensor],
    bias: Optional[Tensor],
    eps: float,
    reducer: Optional[ReducerLike],
) -> Tuple[List[Tensor], Tensor, Tensor, Tensor]:
    mean, var, count = compute_stats_prepared(xs, masks, reducer)
    invstd = torch.rsqrt(var + float(eps))

    channels = xs[0].shape[1]
    weight_used = _prepare_affine(weight, "weight", channels, xs[0])
    bias_used = _prepare_affine(bias, "bias", channels, xs[0])
    dummy = xs[0].new_empty(0)
    weight_arg = dummy if weight_used is None else weight_used
    bias_arg = dummy if bias_used is None else bias_used

    flat: List[Tensor] = []
    for x, mask in zip(xs, masks):
        flat.extend([x, mask])

    outputs = _MaskedNormFn.apply(
        weight_arg,
        bias_arg,
        mean,
        invstd,
        count,
        weight_used is not None,
        bias_used is not None,
        reducer,
        *flat,
    )
    if isinstance(outputs, Tensor):
        outputs = (outputs,)
    return list(outputs), mean, var, count


def eval_forward_prepared(
    xs: Sequence[Tensor],
    masks: Sequence[Tensor],
    weight: Optional[Tensor],
    bias: Optional[Tensor],
    mean: Tensor,
    var: Tensor,
    eps: float,
    reducer: Optional[ReducerLike] = None,
) -> List[Tensor]:
    channels = xs[0].shape[1]
    weight_used = _prepare_affine(weight, "weight", channels, xs[0])
    bias_used = _prepare_affine(bias, "bias", channels, xs[0])
    dummy = xs[0].new_empty(0)
    mean64 = mean.to(device=xs[0].device, dtype=torch.float64)
    invstd = torch.rsqrt(
        var.to(device=xs[0].device, dtype=torch.float64) + float(eps)
    )
    flat: List[Tensor] = []
    for x, mask in zip(xs, masks):
        flat.extend([x, mask])
    outputs = _MaskedEvalFn.apply(
        dummy if weight_used is None else weight_used,
        dummy if bias_used is None else bias_used,
        mean64,
        invstd,
        weight_used is not None,
        bias_used is not None,
        reducer,
        *flat,
    )
    if isinstance(outputs, Tensor):
        outputs = (outputs,)
    return list(outputs)


def update_running_stats(
    running_mean: Optional[Tensor],
    running_var: Optional[Tensor],
    batch_mean: Tensor,
    batch_var: Tensor,
    count: Tensor,
    momentum: Optional[float],
    num_batches_tracked: Optional[Tensor] = None,
) -> None:
    """Update running buffers without touching channels with no valid pixels."""

    if (running_mean is None) != (running_var is None):
        raise ValueError("running_mean and running_var must be provided together")
    if running_mean is None or running_var is None:
        return

    count = count.to(device=batch_mean.device)
    valid_any = bool((count > 0).any().item())
    if not valid_any:
        return

    with torch.no_grad():
        if num_batches_tracked is not None:
            num_batches_tracked.add_(1)
            if momentum is None:
                momentum_value = 1.0 / float(num_batches_tracked.item())
            else:
                momentum_value = float(momentum)
        elif momentum is None:
            momentum_value = 1.0
        else:
            momentum_value = float(momentum)

        mean_update = batch_mean.to(
            device=running_mean.device, dtype=running_mean.dtype
        )
        new_mean = torch.where(
            count > 0,
            mean_update.reshape(-1),
            running_mean.reshape(-1),
        ).reshape_as(running_mean)

        count_double = count.to(torch.float64)
        denom = (count_double - 1.0).clamp_min(1.0)
        unbiased = torch.where(
            count_double > 1.0,
            batch_var.to(torch.float64) * count_double / denom,
            torch.zeros_like(batch_var, dtype=torch.float64),
        ).to(device=running_var.device, dtype=running_var.dtype)
        decayed = (1.0 - momentum_value) * running_var + momentum_value * unbiased
        new_var = torch.where(
            count > 1,
            decayed.reshape(-1),
            running_var.reshape(-1),
        ).reshape_as(running_var)

        running_mean.copy_(new_mean)
        running_var.copy_(new_var)


_update_running_buffers = update_running_stats


def masked_batch_norm(
    input: Any = None,
    mask: Any = None,
    weight: Optional[Tensor] = None,
    bias: Optional[Tensor] = None,
    running_mean: Optional[Tensor] = None,
    running_var: Optional[Tensor] = None,
    eps: float = 1e-5,
    momentum: Optional[float] = 0.1,
    training: bool = True,
    *,
    inputs: Any = None,
    masks: Any = None,
    gamma: Optional[Tensor] = None,
    beta: Optional[Tensor] = None,
    process_group: Any = None,
    group: Any = None,
    world_size: Optional[int] = None,
    num_replicas: Optional[int] = None,
    rank: Optional[int] = None,
    all_reduce: Optional[Callable[[Tensor], Optional[Tensor]]] = None,
    reducer: Optional[ReducerLike] = None,
    update_running_stats: bool = True,
    num_batches_tracked: Optional[Tensor] = None,
    return_stats: bool = False,
    return_running_stats: Optional[bool] = None,
) -> Any:
    """Masked spatial normalization for one shard or a set of replicas.

    If ``input`` is a tensor the result has the same shape.  If it is a nested
    list/tuple of shards, the output preserves that structure.  All shards
    contribute to one global per-channel mean and variance.

    Invalid pixels are replaced by zero before statistics are formed, are zero
    after the affine transform, and have exactly zero input gradient.
    """

    if inputs is not None:
        if input is not None:
            raise ValueError("provide only one of input and inputs")
        input = inputs
    if masks is not None:
        if mask is not None:
            raise ValueError("provide only one of mask and masks")
        mask = masks
    if gamma is not None:
        if weight is not None:
            raise ValueError("provide only one of weight and gamma")
        weight = gamma
    if beta is not None:
        if bias is not None:
            raise ValueError("provide only one of bias and beta")
        bias = beta
    if input is None:
        raise ValueError("input must not be None")
    if process_group is None and group is not None:
        process_group = group
    if world_size is None and num_replicas is not None:
        world_size = num_replicas
    if (
        process_group is None
        and all_reduce is None
        and world_size is not None
        and int(world_size) > 1
    ):
        try:
            import torch.distributed as dist

            if dist.is_available() and dist.is_initialized():
                process_group = dist.group.WORLD
        except ImportError:
            pass
    if return_running_stats is not None:
        return_stats = bool(return_running_stats)
    if (running_mean is None) != (running_var is None):
        raise ValueError("running_mean and running_var must be provided together")

    xs, masks_bool, _ = prepare_masked_pairs(input, mask)
    reducer = _coerce_reducer(reducer)
    if reducer is None:
        reducer = make_reducer(process_group=process_group, all_reduce=all_reduce)

    if training:
        ys, batch_mean, batch_var, count = training_forward_prepared(
            xs, masks_bool, weight, bias, eps, reducer
        )
    else:
        if running_mean is None or running_var is None:
            ys, batch_mean, batch_var, count = training_forward_prepared(
                xs, masks_bool, weight, bias, eps, reducer
            )
        else:
            batch_mean = running_mean.detach().clone()
            batch_var = running_var.detach().clone()
            count = torch.zeros(
                xs[0].shape[1], dtype=torch.float64, device=xs[0].device
            )
            for mask in masks_bool:
                count = count + mask.sum(
                    dim=(0, 2, 3), dtype=torch.float64
                )
            (count,) = _reduce_group(reducer, [count])
            ys = eval_forward_prepared(
                xs,
                masks_bool,
                weight,
                bias,
                running_mean,
                running_var,
                eps,
                reducer,
            )

    if training and update_running_stats:
        _update_running_buffers(
            running_mean,
            running_var,
            batch_mean,
            batch_var,
            count,
            momentum,
            num_batches_tracked=num_batches_tracked,
        )

    output = rebuild_like(input, ys)
    stats = MaskedBatchNormStats(
        mean=batch_mean,
        var=batch_var,
        count=count,
        running_mean=running_mean,
        running_var=running_var,
    )
    result = MaskedBatchNormResult(
        output=output,
        stats=stats,
        running_mean=running_mean,
        running_var=running_var,
    )
    return result if return_stats else output


def distributed_masked_batch_norm(*args, **kwargs):
    """Alias for :func:`masked_batch_norm` emphasizing cross-replica use."""

    return masked_batch_norm(*args, **kwargs)


def masked_batch_norm_with_stats(*args, **kwargs):
    """Call :func:`masked_batch_norm` and always return its result object."""

    kwargs["return_stats"] = True
    return masked_batch_norm(*args, **kwargs)


masked_batch_norm_forward = masked_batch_norm


__all__ = [
    "AllReduceReducer",
    "MaskedBatchNormResult",
    "MaskedBatchNormStats",
    "compute_masked_stats",
    "compute_stats_prepared",
    "distributed_masked_batch_norm",
    "eval_forward_prepared",
    "flatten_masked_pairs",
    "make_reducer",
    "masked_batch_norm",
    "masked_batch_norm_forward",
    "masked_batch_norm_with_stats",
    "prepare_masked_pairs",
    "rebuild_like",
    "training_forward_prepared",
    "update_running_stats",
]
