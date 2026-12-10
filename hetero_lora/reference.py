"""Straightforward per-request reference math and serial baseline.

These helpers are intentionally simple and loop over requests one at a time;
they define the numerical contract that the grouped engine must match.  The
acceptance script ships its own independent reference as well.
"""

from __future__ import annotations

from typing import Any, Optional, Sequence

import numpy as np

from .types import BatchRequest, LoRAAdapter


def reference_request(
    hidden_states: np.ndarray,
    base_weight: np.ndarray,
    adapter: Optional[LoRAAdapter] = None,
    scale: Optional[float] = None,
    length: Optional[int] = None,
) -> np.ndarray:
    """Compute one request independently: ``y = x @ W_base.T + s * B A x``."""
    x = np.asarray(hidden_states)
    weight = np.asarray(base_weight)
    if length is not None:
        x = x[: int(length)]

    output = x @ weight.T
    if adapter is not None and not adapter.is_passthrough:
        coefficient = adapter.scale if scale is None else float(scale)
        hidden_rank = x @ adapter.lora_A.T
        delta = hidden_rank @ adapter.lora_B.T
        output = output + coefficient * delta
    return output


def sequential_reference(
    requests: Sequence[BatchRequest],
    base_weight: np.ndarray,
) -> list:
    """The naive one-request-at-a-time loop used as the throughput baseline.

    Returns outputs in request sequence order (the same order as ``requests``).
    """
    outputs = []
    for request in requests:
        outputs.append(
            reference_request(
                request.hidden_states,
                base_weight,
                adapter=request.adapter,
                scale=request.scale,
                length=request.length,
            )
        )
    return outputs


def max_abs_error(actual: Sequence[np.ndarray], expected: Sequence[np.ndarray]) -> float:
    """Maximum absolute elementwise error across aligned output lists."""
    worst = 0.0
    for index, (got, want) in enumerate(zip(actual, expected)):
        got_array = np.asarray(got)
        want_array = np.asarray(want)
        if got_array.shape != want_array.shape:
            raise AssertionError(
                f"output {index} shape mismatch: {got_array.shape} != {want_array.shape}"
            )
        error = float(np.max(np.abs(got_array - want_array))) if got_array.size else 0.0
        worst = max(worst, error)
    return worst


def python_scalar_matmul(a: Sequence[Sequence[float]], b: Sequence[Sequence[float]]) -> list:
    """Dependency-free float64 triple-loop matmul used by tiny numerical tests."""
    rows_a = len(a)
    cols_a = len(a[0])
    cols_b = len(b[0])
    result = [[0.0 for _ in range(cols_b)] for _ in range(rows_a)]
    for i in range(rows_a):
        row_a = a[i]
        row_result = result[i]
        for k in range(cols_a):
            value = row_a[k]
            if value == 0.0:
                continue
            row_b = b[k]
            for j in range(cols_b):
                row_result[j] += value * row_b[j]
    return result
