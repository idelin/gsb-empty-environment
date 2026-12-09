"""Deterministic global-batch execution across shards and micro-batches."""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Sequence

import torch
import torch.nn.functional as F
from torch import nn

from .model import NestedResidualNetwork


@dataclass(frozen=True)
class MicroBatchPlan:
    shard_id: int
    batch_id: int
    sample_ids: tuple[int, ...]


@dataclass(frozen=True)
class ExecutionPlan:
    batches: tuple[MicroBatchPlan, ...]
    num_shards: int
    shard_sizes: tuple[int, ...]
    microbatch_sizes: tuple[tuple[int, ...], ...]

    @property
    def empty_shard_ids(self) -> tuple[int, ...]:
        return tuple(
            shard_id for shard_id, size in enumerate(self.shard_sizes) if size == 0
        )

    @property
    def all_sample_ids(self) -> tuple[int, ...]:
        ids: list[int] = []
        for batch in self.batches:
            ids.extend(batch.sample_ids)
        return tuple(ids)

    def validate(self, global_batch_size: int) -> None:
        expected = tuple(range(global_batch_size))
        actual = self.all_sample_ids
        if actual != expected:
            raise ValueError(
                "execution plan must cover global sample ids in canonical order; "
                f"expected {expected}, got {actual}"
            )
        if sum(self.shard_sizes) != global_batch_size:
            raise ValueError("shard sizes do not sum to global batch size")


def make_execution_plan(
    global_batch_size: int,
    shard_sizes: Sequence[int] | None = None,
    microbatch_sizes: Sequence[Sequence[int] | int] | None = None,
) -> ExecutionPlan:
    """Create an ordered, non-overlapping shard/micro-batch plan.

    ``shard_sizes`` may contain zeros to model empty shards.  Each entry of
    ``microbatch_sizes`` describes the positive-or-zero micro-batch sizes in one
    shard.  An empty tuple means that shard has no micro-batch.
    """

    total = int(global_batch_size)
    if total < 0:
        raise ValueError("global_batch_size must be non-negative")
    if shard_sizes is None:
        shard_sizes = (total,)
    normalized_shards = tuple(int(size) for size in shard_sizes)
    if any(size < 0 for size in normalized_shards):
        raise ValueError("shard sizes must be non-negative")
    if sum(normalized_shards) != total:
        raise ValueError(
            f"shard sizes sum to {sum(normalized_shards)}, expected {total}"
        )

    if microbatch_sizes is None:
        normalized_micro: tuple[tuple[int, ...], ...] = tuple(
            (size,) if size > 0 else () for size in normalized_shards
        )
    else:
        if len(microbatch_sizes) != len(normalized_shards):
            raise ValueError("one micro-batch specification is required per shard")
        normalized_micro = []
        for specification in microbatch_sizes:
            if isinstance(specification, int):
                sizes = (specification,)
            else:
                sizes = tuple(int(size) for size in specification)
            if any(size < 0 for size in sizes):
                raise ValueError("micro-batch sizes must be non-negative")
            if sum(sizes) != normalized_shards[len(normalized_micro)]:
                raise ValueError(
                    "micro-batch sizes do not sum to the corresponding shard size"
                )
            normalized_micro.append(sizes)
        normalized_micro = tuple(normalized_micro)

    batches: list[MicroBatchPlan] = []
    cursor = 0
    batch_id = 0
    for shard_id, (shard_size, sizes) in enumerate(zip(normalized_shards, normalized_micro)):
        shard_cursor = cursor
        for micro_size in sizes:
            ids = tuple(range(shard_cursor, shard_cursor + micro_size))
            if micro_size > 0:
                batches.append(
                    MicroBatchPlan(
                        shard_id=shard_id,
                        batch_id=batch_id,
                        sample_ids=ids,
                    )
                )
            shard_cursor += micro_size
            batch_id += 1
        if shard_cursor != cursor + shard_size:
            raise RuntimeError("internal plan construction error")
        cursor += shard_size

    plan = ExecutionPlan(
        batches=tuple(batches),
        num_shards=len(normalized_shards),
        shard_sizes=normalized_shards,
        microbatch_sizes=normalized_micro,
    )
    plan.validate(total)
    return plan


@dataclass
class StepResult:
    output: torch.Tensor
    loss: float
    gradients: dict[str, torch.Tensor | None]
    plan: ExecutionPlan
    batch_count: int = 0
    empty_shard_ids: tuple[int, ...] = field(default_factory=tuple)


def snapshot_gradients(model: nn.Module) -> dict[str, torch.Tensor | None]:
    return {
        name: None if parameter.grad is None else parameter.grad.detach().clone()
        for name, parameter in model.named_parameters()
    }


def run_microbatch(
    model: NestedResidualNetwork,
    inputs: torch.Tensor,
    targets: torch.Tensor,
    sample_ids: Sequence[int],
    global_batch_size: int,
) -> tuple[torch.Tensor, torch.Tensor]:
    """Run one canonical global-id micro-batch and accumulate parameter grads."""

    ids = list(int(sample_id) for sample_id in sample_ids)
    if not ids:
        raise ValueError("run_microbatch requires at least one sample; empty shards are skipped")
    batch_inputs = inputs[ids]
    batch_targets = targets[ids]
    id_tensor = torch.tensor(ids, dtype=torch.long, device=inputs.device)
    logits = model(batch_inputs, id_tensor)
    expected_shape = (len(ids), model.num_classes)
    if tuple(logits.shape) != expected_shape:
        raise RuntimeError(
            f"model output shape {tuple(logits.shape)} != expected {expected_shape}"
        )
    summed_loss = F.cross_entropy(logits, batch_targets, reduction="sum")
    loss = summed_loss / float(global_batch_size)
    loss.backward()
    return logits.detach(), loss.detach()


def run_plan(
    model: NestedResidualNetwork,
    plan: ExecutionPlan,
    inputs: torch.Tensor,
    targets: torch.Tensor,
    global_batch_size: int | None = None,
) -> StepResult:
    """Execute a plan with gradient accumulation into one replicated model."""

    global_size = int(inputs.shape[0] if global_batch_size is None else global_batch_size)
    if targets.shape[0] != global_size or inputs.shape[0] != global_size:
        raise ValueError("inputs and targets must describe the same global batch")
    plan.validate(global_size)
    model.train()
    model.zero_grad(set_to_none=True)

    parameter_dtype = next(model.parameters()).dtype
    output = torch.empty(
        (global_size, model.num_classes), dtype=parameter_dtype, device=inputs.device
    )
    total_loss = 0.0
    for batch in plan.batches:
        logits, loss = run_microbatch(
            model,
            inputs,
            targets,
            batch.sample_ids,
            global_size,
        )
        output[list(batch.sample_ids)] = logits.to(dtype=parameter_dtype)
        total_loss += float(loss.item())

    return StepResult(
        output=output,
        loss=total_loss,
        gradients=snapshot_gradients(model),
        plan=plan,
        batch_count=len(plan.batches),
        empty_shard_ids=plan.empty_shard_ids,
    )


def compare_step_results(
    reference: StepResult,
    candidate: StepResult,
    tolerance: float = 1e-6,
) -> dict[str, Any]:
    """Compare assembled outputs and every trainable parameter gradient."""

    if reference.output.shape != candidate.output.shape:
        raise AssertionError(
            f"output shape mismatch: {reference.output.shape} vs {candidate.output.shape}"
        )
    output_difference = (reference.output.detach() - candidate.output.detach()).abs()
    max_output = float(output_difference.max().item()) if output_difference.numel() else 0.0
    if not torch.isfinite(output_difference).all():
        raise AssertionError("non-finite output difference detected")

    max_gradient = 0.0
    worst_parameter = ""
    compared_parameters = 0
    for name, reference_gradient in reference.gradients.items():
        candidate_gradient = candidate.gradients.get(name)
        if reference_gradient is None and candidate_gradient is None:
            continue
        if reference_gradient is None or candidate_gradient is None:
            raise AssertionError(
                f"gradient presence mismatch for {name}: "
                f"reference={reference_gradient is not None}, candidate={candidate_gradient is not None}"
            )
        if reference_gradient.shape != candidate_gradient.shape:
            raise AssertionError(f"gradient shape mismatch for {name}")
        difference = (reference_gradient - candidate_gradient).abs()
        if not torch.isfinite(difference).all():
            raise AssertionError(f"non-finite gradient difference for {name}")
        parameter_max = float(difference.max().item())
        compared_parameters += 1
        if parameter_max > max_gradient:
            max_gradient = parameter_max
            worst_parameter = name

    max_error = max(max_output, max_gradient)
    if max_error > tolerance:
        raise AssertionError(
            f"maximum absolute error {max_error:.12g} exceeds tolerance {tolerance:g}; "
            f"output={max_output:.12g}, gradient={max_gradient:.12g} ({worst_parameter})"
        )
    return {
        "max_output_abs_diff": max_output,
        "max_gradient_abs_diff": max_gradient,
        "max_abs_error": max_error,
        "worst_parameter": worst_parameter,
        "compared_parameters": compared_parameters,
        "tolerance": tolerance,
        "passed": True,
    }
