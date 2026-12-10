"""Dependency-light NumPy oracle for the same AdaLN shard contract.

The PyTorch module in :mod:`cross_shard_adaln.module` is the production
training-host integration.  This module provides an independent CPU oracle
with explicit forward and backward formulas so the alignment matrix can be
checked even when PyTorch is not installed.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any

import numpy as np

from .sharding import ShardPlan, make_shard_plan

TOLERANCE = 1e-6
WORST_KEYS = (
    "forward_output",
    "modulation",
    "loss_value",
    "projection_weight_gradient",
    "projection_bias_gradient",
    "condition_gradient",
    "projection_weight_parameter",
    "projection_bias_parameter",
)


@dataclass
class NumpyCaseReport:
    passed: bool
    tolerance: float
    worst_errors: dict[str, float]
    loss_trajectory_reference: list[float]
    loss_trajectory_sharded: list[float]
    config: dict[str, Any]


def max_abs_difference(left: np.ndarray, right: np.ndarray) -> float:
    return float(np.max(np.abs(left.astype(np.float64) - right.astype(np.float64))))


def layer_norm_forward(hidden: np.ndarray, eps: float) -> np.ndarray:
    mean = hidden.mean(axis=-1, keepdims=True)
    centered = hidden - mean
    variance = (centered * centered).mean(axis=-1, keepdims=True)
    inverse_std = 1.0 / np.sqrt(variance + eps)
    return centered * inverse_std, inverse_std


def layer_norm_backward(
    normalized: np.ndarray,
    upstream: np.ndarray,
    inverse_std: np.ndarray,
) -> np.ndarray:
    if normalized.shape[-1] == 0:
        return np.zeros_like(upstream)
    mean_upstream = upstream.mean(axis=-1, keepdims=True)
    mean_normalized_upstream = (normalized * upstream).mean(axis=-1, keepdims=True)
    return inverse_std * (
        upstream - mean_upstream - normalized * mean_normalized_upstream
    )


def split_full_projection(weight, bias, plan: ShardPlan):
    hidden_size = plan.total_size
    cond_dim = weight.shape[1]
    weight_by_group = weight.reshape(6, hidden_size, cond_dim)
    bias_by_group = bias.reshape(6, hidden_size)
    weight_shards: list[np.ndarray] = []
    bias_shards: list[np.ndarray] = []
    for offset, shard_size in plan.bounds():
        weight_shards.append(
            np.ascontiguousarray(
                weight_by_group[:, offset : offset + shard_size, :].reshape(
                    6 * shard_size, cond_dim
                )
            )
        )
        bias_shards.append(
            np.ascontiguousarray(
                bias_by_group[:, offset : offset + shard_size].reshape(6 * shard_size)
            )
        )
    return weight_shards, bias_shards


def gather_projection(weight_shards, bias_shards, plan: ShardPlan):
    cond_dim = weight_shards[0].shape[1] if weight_shards else 0
    weight_groups = [
        weight.reshape(6, shard_size, cond_dim)
        for weight, shard_size in zip(weight_shards, plan.sizes)
    ]
    bias_groups = [
        bias.reshape(6, shard_size) for bias, shard_size in zip(bias_shards, plan.sizes)
    ]
    weight = np.concatenate(weight_groups, axis=1).reshape(
        6 * plan.total_size, cond_dim
    )
    bias = np.concatenate(bias_groups, axis=1).reshape(6 * plan.total_size)
    return weight, bias


def reference_forward(hidden, cond, weight, bias, eps):
    batch_size, _, hidden_size = hidden.shape
    modulation = (cond @ weight.T + bias).reshape(batch_size, 6, hidden_size)

    normalized1, inverse_std1 = layer_norm_forward(hidden, eps)
    shift1 = modulation[:, 0, :][:, None, :]
    scale1 = modulation[:, 1, :][:, None, :]
    gate1 = modulation[:, 2, :][:, None, :]
    modulated1 = normalized1 * (1.0 + scale1) + shift1
    branch1 = np.tanh(modulated1)
    output1 = hidden + gate1 * branch1

    normalized2, inverse_std2 = layer_norm_forward(output1, eps)
    shift2 = modulation[:, 3, :][:, None, :]
    scale2 = modulation[:, 4, :][:, None, :]
    gate2 = modulation[:, 5, :][:, None, :]
    modulated2 = normalized2 * (1.0 + scale2) + shift2
    branch2 = np.tanh(modulated2)
    output = output1 + gate2 * branch2

    cache = {
        "normalized1": normalized1,
        "normalized2": normalized2,
        "branch1": branch1,
        "branch2": branch2,
        "gate1": gate1,
        "gate2": gate2,
        "scale1": scale1,
        "scale2": scale2,
        "inverse_std1": inverse_std1,
        "inverse_std2": inverse_std2,
    }
    return output, modulation, cache


def reference_backward(upstream_loss, cond, weight, cache):
    gate_gradient2 = np.sum(upstream_loss * cache["branch2"], axis=1)
    branch_upstream2 = upstream_loss * cache["gate2"]
    modulated_upstream2 = branch_upstream2 * (1.0 - cache["branch2"] ** 2)
    shift_gradient2 = np.sum(modulated_upstream2, axis=1)
    scale_gradient2 = np.sum(modulated_upstream2 * cache["normalized2"], axis=1)
    normalized_upstream2 = modulated_upstream2 * (1.0 + cache["scale2"])
    upstream_output1 = upstream_loss + layer_norm_backward(
        cache["normalized2"],
        normalized_upstream2,
        cache["inverse_std2"],
    )

    gate_gradient1 = np.sum(upstream_output1 * cache["branch1"], axis=1)
    branch_upstream1 = upstream_output1 * cache["gate1"]
    modulated_upstream1 = branch_upstream1 * (1.0 - cache["branch1"] ** 2)
    shift_gradient1 = np.sum(modulated_upstream1, axis=1)
    scale_gradient1 = np.sum(modulated_upstream1 * cache["normalized1"], axis=1)
    normalized_upstream1 = modulated_upstream1 * (1.0 + cache["scale1"])
    hidden_gradient = upstream_output1 + layer_norm_backward(
        cache["normalized1"],
        normalized_upstream1,
        cache["inverse_std1"],
    )
    _ = hidden_gradient

    modulation_gradient = np.stack(
        (
            shift_gradient1,
            scale_gradient1,
            gate_gradient1,
            shift_gradient2,
            scale_gradient2,
            gate_gradient2,
        ),
        axis=1,
    )
    projected_gradient = modulation_gradient.reshape(
        modulation_gradient.shape[0], 6 * cache["normalized1"].shape[-1]
    )
    weight_gradient = projected_gradient.T @ cond
    bias_gradient = projected_gradient.sum(axis=0)
    condition_gradient = projected_gradient @ weight
    return weight_gradient, bias_gradient, condition_gradient


def _shard_block_forward(hidden_shards, modulation_shards, plan, group_offset, eps):
    total_sum = np.sum(
        np.stack([shard.sum(axis=-1, keepdims=True) for shard in hidden_shards], axis=0),
        axis=0,
    )
    mean = total_sum / plan.total_size
    centered_square_sum = np.sum(
        np.stack(
            [((shard - mean) ** 2).sum(axis=-1, keepdims=True) for shard in hidden_shards],
            axis=0,
        ),
        axis=0,
    )
    variance = centered_square_sum / plan.total_size
    inverse_std = 1.0 / np.sqrt(variance + eps)
    normalized_shards = [(shard - mean) * inverse_std for shard in hidden_shards]

    output_shards = []
    caches = []
    for hidden_shard, normalized, modulation, shard_size in zip(
        hidden_shards, normalized_shards, modulation_shards, plan.sizes
    ):
        shift = modulation[:, group_offset, :][:, None, :]
        scale = modulation[:, group_offset + 1, :][:, None, :]
        gate = modulation[:, group_offset + 2, :][:, None, :]
        modulated = normalized * (1.0 + scale) + shift
        branch = np.tanh(modulated)
        output_shards.append(hidden_shard + gate * branch)
        caches.append(
            {"normalized": normalized, "branch": branch, "gate": gate, "scale": scale}
        )
    for cache in caches:
        cache["inverse_std"] = inverse_std
    return output_shards, caches, inverse_std


def sharded_forward(hidden, cond, weight_shards, bias_shards, plan, eps):
    hidden_shards = [
        hidden[..., offset : offset + shard_size]
        for offset, shard_size in plan.bounds()
    ]
    modulation_shards = [
        (cond @ weight_shard.T + bias_shard).reshape(cond.shape[0], 6, shard_size)
        for weight_shard, bias_shard, shard_size in zip(
            weight_shards, bias_shards, plan.sizes
        )
    ]

    output_shards1, cache1, _ = _shard_block_forward(
        hidden_shards, modulation_shards, plan, 0, eps
    )
    output_shards2, cache2, inverse_std2 = _shard_block_forward(
        output_shards1, modulation_shards, plan, 3, eps
    )
    output = np.concatenate(output_shards2, axis=-1)
    modulation = np.stack(
        [
            np.concatenate([shard[:, group, :] for shard in modulation_shards], axis=1)
            for group in range(6)
        ],
        axis=1,
    )
    return output, modulation, cache1, cache2


def sharded_backward(upstream_loss, cond, weight_shards, cache1, cache2, plan):
    cond_dim = cond.shape[1]
    batch_size = cond.shape[0]
    upstream_shards = [
        upstream_loss[..., offset : offset + shard_size]
        for offset, shard_size in plan.bounds()
    ]

    block2_shift_gradients = []
    block2_scale_gradients = []
    block2_gate_gradients = []
    normalized2_parts = []
    normalized_upstream2_parts = []

    for index, shard_size in enumerate(plan.sizes):
        upstream_shard = upstream_shards[index]
        cache = cache2[index]
        gate_gradient = np.sum(upstream_shard * cache["branch"], axis=1)
        branch_upstream = upstream_shard * cache["gate"]
        modulated_upstream = branch_upstream * (1.0 - cache["branch"] ** 2)
        shift_gradient = np.sum(modulated_upstream, axis=1)
        scale_gradient = np.sum(modulated_upstream * cache["normalized"], axis=1)
        normalized_upstream = modulated_upstream * (1.0 + cache["scale"])

        block2_shift_gradients.append(shift_gradient)
        block2_scale_gradients.append(scale_gradient)
        block2_gate_gradients.append(gate_gradient)
        normalized2_parts.append(cache["normalized"])
        normalized_upstream2_parts.append(normalized_upstream)

    normalized2_full = np.concatenate(normalized2_parts, axis=-1)
    normalized_upstream2_full = np.concatenate(normalized_upstream2_parts, axis=-1)
    output1_upstream_from_norm2 = layer_norm_backward(
        normalized2_full,
        normalized_upstream2_full,
        cache2[0]["inverse_std"],
    )
    output1_upstream_shards = [
        upstream_shard
        + output1_upstream_from_norm2[..., offset : offset + shard_size]
        for (offset, shard_size), upstream_shard in zip(plan.bounds(), upstream_shards)
    ]

    weight_gradient_groups = []
    bias_gradient_groups = []
    local_weight_gradients = []
    local_bias_gradients = []
    condition_gradients = []

    for index, shard_size in enumerate(plan.sizes):
        cache = cache1[index]
        upstream_output1 = output1_upstream_shards[index]
        gate_gradient1 = np.sum(upstream_output1 * cache["branch"], axis=1)
        branch_upstream1 = upstream_output1 * cache["gate"]
        modulated_upstream1 = branch_upstream1 * (1.0 - cache["branch"] ** 2)
        shift_gradient1 = np.sum(modulated_upstream1, axis=1)
        scale_gradient1 = np.sum(modulated_upstream1 * cache["normalized"], axis=1)

        modulation_gradient = np.stack(
            (
                shift_gradient1,
                scale_gradient1,
                gate_gradient1,
                block2_shift_gradients[index],
                block2_scale_gradients[index],
                block2_gate_gradients[index],
            ),
            axis=1,
        )
        projected_gradient = modulation_gradient.reshape(batch_size, 6 * shard_size)
        weight_gradient = projected_gradient.T @ cond
        bias_gradient = projected_gradient.sum(axis=0)
        condition_gradient = projected_gradient @ weight_shards[index]

        local_weight_gradients.append(weight_gradient)
        local_bias_gradients.append(bias_gradient)
        weight_gradient_groups.append(weight_gradient.reshape(6, shard_size, cond_dim))
        bias_gradient_groups.append(bias_gradient.reshape(6, shard_size))
        condition_gradients.append(condition_gradient)

    weight_gradient = np.concatenate(weight_gradient_groups, axis=1).reshape(
        6 * plan.total_size, cond_dim
    )
    bias_gradient = np.concatenate(bias_gradient_groups, axis=1).reshape(
        6 * plan.total_size
    )
    condition_gradient = np.sum(np.stack(condition_gradients, axis=0), axis=0)
    return (
        weight_gradient,
        bias_gradient,
        condition_gradient,
        local_weight_gradients,
        local_bias_gradients,
    )


def run_numpy_case(
    hidden_size,
    num_shards=1,
    *,
    steps=10,
    lr=0.05,
    cond_dim=12,
    batch_size=2,
    seq_len=4,
    eps=1e-6,
    dtype=np.float64,
    seed=20261211,
    shard_sizes=None,
    gate_scale=0.0,
    tolerance=TOLERANCE,
):
    rng = np.random.default_rng(seed)
    plan = make_shard_plan(hidden_size, num_shards, shard_sizes=shard_sizes)

    hidden = rng.normal(0.0, 0.65, size=(batch_size, seq_len, hidden_size)).astype(dtype)
    condition = rng.normal(0.0, 0.45, size=(batch_size, cond_dim)).astype(dtype)
    target = rng.normal(0.0, 0.65, size=(batch_size, seq_len, hidden_size)).astype(dtype)

    weight = np.zeros((6 * hidden_size, cond_dim), dtype=dtype)
    bias = np.zeros(6 * hidden_size, dtype=dtype)
    if gate_scale != 0.0:
        weight_by_group = weight.reshape(6, hidden_size, cond_dim)
        bias_by_group = bias.reshape(6, hidden_size)
        for gate_group in (2, 5):
            weight_by_group[gate_group] = rng.normal(
                0.0, gate_scale, size=(hidden_size, cond_dim)
            ).astype(dtype)
            bias_by_group[gate_group] = rng.normal(
                0.0, gate_scale, size=(hidden_size,)
            ).astype(dtype)

    weight_shards, bias_shards = split_full_projection(weight, bias, plan)
    worst_errors = {key: 0.0 for key in WORST_KEYS}
    loss_reference_history = []
    loss_sharded_history = []
    element_count = batch_size * seq_len * hidden_size

    for _ in range(steps):
        reference_output, reference_modulation, reference_cache = reference_forward(
            hidden, condition, weight, bias, eps
        )
        sharded_output, sharded_modulation, cache1, cache2 = sharded_forward(
            hidden, condition, weight_shards, bias_shards, plan, eps
        )

        reference_loss = float(np.mean((reference_output - target) ** 2))
        sharded_loss = float(np.mean((sharded_output - target) ** 2))
        loss_reference_history.append(reference_loss)
        loss_sharded_history.append(sharded_loss)

        reference_upstream = 2.0 * (reference_output - target) / element_count
        sharded_upstream = 2.0 * (sharded_output - target) / element_count
        reference_weight_grad, reference_bias_grad, reference_cond_grad = reference_backward(
            reference_upstream, condition, weight, reference_cache
        )
        (
            sharded_weight_grad,
            sharded_bias_grad,
            sharded_cond_grad,
            local_weight_grads,
            local_bias_grads,
        ) = sharded_backward(
            sharded_upstream, condition, weight_shards, cache1, cache2, plan
        )

        metrics = {
            "forward_output": max_abs_difference(reference_output, sharded_output),
            "modulation": max_abs_difference(reference_modulation, sharded_modulation),
            "loss_value": abs(reference_loss - sharded_loss),
            "projection_weight_gradient": max_abs_difference(
                reference_weight_grad, sharded_weight_grad
            ),
            "projection_bias_gradient": max_abs_difference(
                reference_bias_grad, sharded_bias_grad
            ),
            "condition_gradient": max_abs_difference(
                reference_cond_grad, sharded_cond_grad
            ),
        }

        weight -= lr * reference_weight_grad
        bias -= lr * reference_bias_grad
        for index in range(plan.num_shards):
            weight_shards[index] -= lr * local_weight_grads[index]
            bias_shards[index] -= lr * local_bias_grads[index]

        gathered_weight, gathered_bias = gather_projection(weight_shards, bias_shards, plan)
        metrics["projection_weight_parameter"] = max_abs_difference(weight, gathered_weight)
        metrics["projection_bias_parameter"] = max_abs_difference(bias, gathered_bias)
        for key, value in metrics.items():
            worst_errors[key] = max(worst_errors[key], value)

    passed = all(value <= tolerance for value in worst_errors.values())
    return NumpyCaseReport(
        passed=passed,
        tolerance=tolerance,
        worst_errors=worst_errors,
        loss_trajectory_reference=loss_reference_history,
        loss_trajectory_sharded=loss_sharded_history,
        config={
            "hidden_size": hidden_size,
            "num_shards": num_shards,
            "shard_sizes": tuple(plan.sizes),
            "dtype": str(np.dtype(dtype)),
            "seed": seed,
            "gate_scale": gate_scale,
            "steps": steps,
        },
    )


def default_numpy_specs(quick=False):
    dimensions = (11, 17, 37) if quick else (11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47)
    specs = []
    for num_shards in range(1, 9):
        for hidden_size in dimensions:
            specs.append(
                {
                    "hidden_size": hidden_size,
                    "num_shards": num_shards,
                    "seed": 500_000 + hidden_size * 100 + num_shards,
                }
            )
    return specs


def run_numpy_suite(*, quick=False, **case_kwargs):
    reports = [run_numpy_case(**spec, **case_kwargs) for spec in default_numpy_specs(quick=quick)]
    worst_errors = {key: 0.0 for key in WORST_KEYS}
    for report in reports:
        for key, value in report.worst_errors.items():
            worst_errors[key] = max(worst_errors[key], value)
    return {
        "passed": all(report.passed for report in reports),
        "case_count": len(reports),
        "tolerance": case_kwargs.get("tolerance", TOLERANCE),
        "worst_errors": worst_errors,
        "reports": reports,
    }
