"""Window-level gradient aggregation with globally consistent sample weights.

The normalization denominator is the **total effective weight across the whole
window and all shards**.  Normalizing each shard separately (the bug described
in the task) would give different scaling whenever shards carry different
sample counts or arrive out of order; here every microbatch contributes
``weight_i * grad_i`` and the window gradient is
``sum_i weight_i * grad_i / sum_i weight_i`` in canonical slot order.

The same :func:`aggregate_window_gradients` is used by both the coordinator and
the single-copy continuous reference, so numerical trajectories share the exact
operation sequence.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any, Literal

import torch
import torch.nn as nn

from .errors import ConfigurationError
from .records import GradientDict, MicroBatch

WeightMode = Literal["sample_weighted", "microbatch_equal", "raw_sum"]

_WEIGHT_MODES = ("sample_weighted", "microbatch_equal", "raw_sum")


@dataclass
class AggregationInfo:
    window_id: int | None
    valid_count: int
    bad_count: int
    total_weight: float
    weight_mode: WeightMode
    parameter_names: tuple[str, ...]

    def to_dict(self) -> dict[str, Any]:
        return {
            "window_id": self.window_id,
            "valid_count": self.valid_count,
            "bad_count": self.bad_count,
            "total_weight": self.total_weight,
            "weight_mode": self.weight_mode,
            "parameter_names": list(self.parameter_names),
        }


def canonical_records(records: list[MicroBatch]) -> list[MicroBatch]:
    """Return valid records in deterministic canonical slot/seq order."""
    valid = [record for record in records if record.valid and record.gradients is not None]
    return sorted(
        valid,
        key=lambda record: (
            record.window_id if record.window_id is not None else 0,
            record.slot if record.slot is not None else record.seq,
            record.seq,
        ),
    )


def _record_weight(record: MicroBatch, mode: WeightMode) -> float:
    if mode == "microbatch_equal":
        return 1.0
    if mode == "raw_sum":
        return 1.0
    return float(record.sample_weight)


def aggregate_window_gradients(
    records: list[MicroBatch],
    *,
    weight_mode: WeightMode = "sample_weighted",
    window_id: int | None = None,
) -> tuple[GradientDict | None, AggregationInfo]:
    """Aggregate one closed window.

    Returns ``(gradients, info)`` where ``gradients`` is ``None`` for an empty
    window (no usable valid microbatch or zero total effective weight).  The
    returned tensors are newly allocated accumulators; input microbatch
    gradients are never modified.
    """
    if weight_mode not in _WEIGHT_MODES:
        raise ConfigurationError(f"Unknown weight_mode {weight_mode!r}; expected {_WEIGHT_MODES}")

    bad_count = sum(1 for record in records if not record.valid)
    ordered = canonical_records(records)
    wid = window_id
    if wid is None and records:
        first = records[0]
        wid = first.window_id

    if not ordered:
        info = AggregationInfo(wid, 0, bad_count, 0.0, weight_mode, ())
        return None, info

    weights = [_record_weight(record, weight_mode) for record in ordered]
    total_weight = sum(weights)

    if weight_mode == "sample_weighted" and total_weight <= 0.0:
        info = AggregationInfo(wid, len(ordered), bad_count, 0.0, weight_mode, ())
        return None, info

    first_grads = ordered[0].gradients
    assert first_grads is not None
    names = tuple(first_grads.keys())

    accumulators: GradientDict = {}
    reference_dtype: torch.dtype | None = None
    for name in names:
        template = first_grads[name]
        if not torch.is_floating_point(template):
            raise ConfigurationError(
                f"Gradient for parameter {name!r} must be a floating-point tensor, "
                f"got {template.dtype}"
            )
        if reference_dtype is None:
            reference_dtype = template.dtype
        elif template.dtype != reference_dtype:
            raise ConfigurationError(
                f"Inconsistent gradient dtype for {name!r} across microbatches: "
                f"{reference_dtype} vs {template.dtype}"
            )
        accumulators[name] = torch.zeros_like(template)

    for record, weight in zip(ordered, weights):
        grads = record.gradients
        assert grads is not None
        for name in names:
            if name not in grads:
                raise ConfigurationError(
                    f"MicroBatch seq={record.seq} is missing gradient for parameter {name!r}"
                )
            contribution = grads[name]
            if contribution.shape != accumulators[name].shape:
                raise ConfigurationError(
                    f"Gradient shape mismatch for {name!r}: "
                    f"{contribution.shape} vs expected {accumulators[name].shape}"
                )
            accumulators[name].add_(contribution, alpha=float(weight))

    if weight_mode != "raw_sum":
        scale = 1.0 / total_weight
        for name in names:
            accumulators[name].mul_(scale)

    info = AggregationInfo(
        window_id=wid,
        valid_count=len(ordered),
        bad_count=bad_count,
        total_weight=float(total_weight),
        weight_mode=weight_mode,
        parameter_names=names,
    )
    return accumulators, info


def bind_gradients_to_model(
    model: nn.Module,
    gradients: GradientDict,
    *,
    strict: bool = True,
) -> None:
    """Assign aggregated gradients to ``model`` parameters (by name).

    Gradient tensors are cast to the parameter dtype/device so mixed-precision
    or injected float64 gradients cannot break the optimizer.  The same helper
    is used by the reference path.
    """
    named_parameters = dict(model.named_parameters())
    for name, gradient in gradients.items():
        if name not in named_parameters:
            if strict:
                raise ConfigurationError(f"Aggregated gradient references unknown parameter {name!r}")
            continue
        parameter = named_parameters[name]
        bound = gradient
        if bound.dtype != parameter.dtype or bound.device != parameter.device:
            bound = bound.to(device=parameter.device, dtype=parameter.dtype)
        parameter.grad = bound


def harvest_gradients(model: nn.Module) -> GradientDict:
    """Clone current ``.grad`` tensors into a name-keyed dict.

    Use after ``loss.backward()`` for a microbatch when driving the coordinator
    with real autograd gradients.  The model gradients are left untouched.
    """
    harvested: GradientDict = {}
    for name, parameter in model.named_parameters():
        if parameter.grad is None:
            raise ConfigurationError(f"Parameter {name!r} has no .grad; call backward() first")
        harvested[name] = parameter.grad.detach().clone()
    return harvested


def gradient_max_abs(gradients: GradientDict) -> float:
    if not gradients:
        return 0.0
    return float(max(tensor.detach().abs().max().item() for tensor in gradients.values()))
