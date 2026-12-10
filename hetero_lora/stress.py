"""Deterministic mixed-rank stress scenario and independent oracles.

Used by ``hetero_lora.acceptance`` and ``tests/test_hetero_lora.py`` so the
acceptance script and the pytest suite exercise the same contract.
"""

from __future__ import annotations

import time
from dataclasses import dataclass, field
from typing import Callable, Dict, List, Optional, Sequence, Tuple

import numpy as np

from .types import BatchRequest, LoRAAdapter

RANK_MIX = (0, 4, 16, 64)
SCALE_POOL = (0.0, 0.25, 0.5, 0.75, 1.0, 1.5, 2.0)


@dataclass
class JobSpec:
    job_id: int
    rank: int
    adapter: Optional[LoRAAdapter]
    scale: float
    hidden_states: np.ndarray
    slot: int = -1


@dataclass
class StressScenario:
    seed: int
    base_weight: np.ndarray
    jobs: List[JobSpec]
    requests_by_slot: List[BatchRequest]
    slot_of_job: np.ndarray
    references: List[np.ndarray]
    dtype: np.dtype
    dim_in: int
    dim_out: int
    max_rank: int = 64

    def jobs_in_slot_order(self) -> List[JobSpec]:
        by_slot = [None] * len(self.jobs)  # type: ignore[list-item]
        for job in self.jobs:
            by_slot[job.slot] = job
        return by_slot


def independent_reference(
    hidden_states: np.ndarray,
    base_weight: np.ndarray,
    adapter: Optional[LoRAAdapter],
    scale: float,
) -> np.ndarray:
    """Standalone per-request oracle written outside the engine code path."""
    x = np.asarray(hidden_states)
    weight = np.asarray(base_weight)
    result = x @ weight.T
    if adapter is not None and adapter.rank > 0:
        low_rank = x @ adapter.lora_A.T
        delta = low_rank @ adapter.lora_B.T
        result = result + np.asarray(scale, dtype=result.dtype) * delta
    return result


def build_mixed_scenario(
    *,
    seed: int = 20261211,
    batch_size: int = 64,
    dim_in: int = 128,
    dim_out: int = 96,
    min_tokens: int = 16,
    max_tokens: int = 48,
    dtype=np.float64,
    rank_mix: Sequence[int] = RANK_MIX,
    scale_pool: Sequence[float] = SCALE_POOL,
) -> StressScenario:
    """Build a shuffled mixed-rank batch with shared base weights.

    Rank assignment is balanced across ``rank_mix`` and then permuted, the
    job->slot table is an independent permutation, and every job draws its own
    scale (including zero).  Each non-zero rank has two distinct adapters so
    equal-rank requests can never silently share weights.
    """
    dtype = np.dtype(dtype)
    rng = np.random.default_rng(seed)

    base_weight = (rng.normal(0.0, 0.10, size=(dim_out, dim_in))).astype(dtype)

    adapters: Dict[Tuple[int, str], LoRAAdapter] = {}
    for rank in rank_mix:
        if rank == 0:
            continue
        for tag in ("a", "b"):
            matrix_a = (rng.normal(0.0, 0.05, size=(rank, dim_in))).astype(dtype)
            matrix_b = (rng.normal(0.0, 0.05, size=(dim_out, rank))).astype(dtype)
            adapters[(rank, tag)] = LoRAAdapter(
                matrix_a,
                matrix_b,
                scale=1.0,
                adapter_id=f"lora-r{rank}-{tag}",
            )
    rank_zero_adapter = LoRAAdapter(
        np.zeros((0, dim_in), dtype=dtype),
        np.zeros((dim_out, 0), dtype=dtype),
        scale=1.0,
        adapter_id="lora-r0-empty",
    )

    balanced_ranks = [rank_mix[index % len(rank_mix)] for index in range(batch_size)]
    assigned_ranks = list(rng.permutation(np.asarray(balanced_ranks)))
    slot_of_job = rng.permutation(batch_size)

    jobs: List[JobSpec] = []
    requests_by_slot: List[Optional[BatchRequest]] = [None] * batch_size
    references: List[np.ndarray] = []

    for job_id in range(batch_size):
        rank = int(assigned_ranks[job_id])
        token_count = int(rng.integers(min_tokens, max_tokens + 1))
        hidden = (rng.standard_normal((token_count, dim_in)) * 0.8).astype(dtype)
        scale = float(scale_pool[int(rng.integers(0, len(scale_pool)))])

        if rank == 0:
            adapter: Optional[LoRAAdapter] = None if job_id % 2 == 0 else rank_zero_adapter
        else:
            tag = "a" if rng.random() < 0.5 else "b"
            adapter = adapters[(rank, tag)]

        slot = int(slot_of_job[job_id])
        job = JobSpec(
            job_id=job_id,
            rank=rank,
            adapter=adapter,
            scale=scale,
            hidden_states=hidden,
            slot=slot,
        )
        jobs.append(job)
        references.append(independent_reference(hidden, base_weight, adapter, scale))
        requests_by_slot[slot] = BatchRequest(
            hidden_states=hidden,
            adapter=adapter,
            scale=scale,
            request_id=job_id,
            slot=slot,
        )

    return StressScenario(
        seed=seed,
        base_weight=base_weight,
        jobs=jobs,
        requests_by_slot=requests_by_slot,  # type: ignore[arg-type]
        slot_of_job=slot_of_job,
        references=references,
        dtype=dtype,
        dim_in=dim_in,
        dim_out=dim_out,
        max_rank=max(int(r) for r in rank_mix),
    )


def serial_loop_outputs(scenario: StressScenario) -> List[np.ndarray]:
    """The straightforward per-request serial loop (slot order)."""
    outputs: List[np.ndarray] = []
    for request in scenario.requests_by_slot:
        outputs.append(
            independent_reference(
                request.hidden_states,
                scenario.base_weight,
                request.adapter,
                request.effective_scale(),
            )
        )
    return outputs


def legacy_buggy_scale_mixup(scenario: StressScenario) -> List[np.ndarray]:
    """Reproduce the legacy failure mode for regression discrimination.

    This mimics the old grouped path: every rank intermediate is padded to the
    maximum rank and the per-request scale register is read from the *next*
    adjacent slot (an off-by-one routing bug), so scales leak to neighbours.
    It is intentionally wrong and must differ from the oracle by far more than
    the acceptance tolerance.
    """
    max_rank = scenario.max_rank
    base_weight = scenario.base_weight
    outputs: List[np.ndarray] = []
    batch_size = len(scenario.requests_by_slot)
    for slot, request in enumerate(scenario.requests_by_slot):
        x = np.asarray(request.hidden_states)
        result = x @ base_weight.T
        adapter = request.adapter
        stale_scale = scenario.requests_by_slot[(slot + 1) % batch_size].effective_scale()
        if adapter is not None and adapter.rank > 0:
            token_count = x.shape[0]
            padded_h = np.zeros((token_count, max_rank), dtype=x.dtype)
            rank_h = x @ adapter.lora_A.T
            padded_h[:, : adapter.rank] = rank_h
            padded_b = np.zeros((adapter.out_features, max_rank), dtype=x.dtype)
            padded_b[:, : adapter.rank] = adapter.lora_B
            delta = padded_h @ padded_b.T
            result = result + stale_scale * delta
        outputs.append(result)
    return outputs


def naive_padded_rank_bytes(scenario: StressScenario, itemsize: int = 8) -> int:
    """Memory a padding-to-max-rank implementation would allocate for H."""
    total_tokens = sum(job.hidden_states.shape[0] for job in scenario.jobs)
    return total_tokens * scenario.max_rank * itemsize


def time_min_ms(call: Callable[[], object], repeats: int, warmup: int = 1) -> Tuple[float, float]:
    """Return ``(min_ms, median_ms)`` over repeated calls."""
    for _ in range(warmup):
        call()
    samples = []
    for _ in range(repeats):
        start = time.perf_counter()
        call()
        samples.append((time.perf_counter() - start) * 1000.0)
    samples.sort()
    median = samples[len(samples) // 2]
    return samples[0], median


def compare_to_job_references(
    scenario: StressScenario,
    outputs_by_request_order: Sequence[np.ndarray],
) -> Tuple[float, int]:
    """Map engine outputs (canonical job order) to oracle references.

    ``outputs_by_request_order[j]`` must be the output of job ``j``.  Returns
    ``(max_abs_error, worst_index)``.
    """
    worst = 0.0
    worst_index = -1
    for job_id, (got, want) in enumerate(zip(outputs_by_request_order, scenario.references)):
        got_array = np.asarray(got)
        if got_array.shape != want.shape:
            raise AssertionError(
                f"job {job_id} shape mismatch: got {got_array.shape}, want {want.shape}"
            )
        error = float(np.max(np.abs(got_array - want))) if got_array.size else 0.0
        if error > worst:
            worst = error
            worst_index = job_id
    return worst, worst_index
