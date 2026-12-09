#!/usr/bin/env python3
"""Strict numerical and invariant acceptance for sequential_monitor.

Run:
    python3 scripts/run_acceptance.py

Options reduce/increase the Monte Carlo workload.  The script uses only the
Python standard library and a deterministic random seed.
"""

from __future__ import annotations

import argparse
import json
import math
import random
import sys
from itertools import permutations
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

import sequential_monitor as sm  # noqa: E402


def check(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)
    print(f"  PASS  {message}")


def normal_batch(rng: random.Random, size: int) -> list[float]:
    return [rng.gauss(0.0, 1.0) for _ in range(size)]


def check_monotonic_and_width() -> None:
    print("\n[1] Monotone significance, range, and shrinking interval")
    rng = random.Random(20261210)
    monitor = sm.SequentialMonitor(confidence_level=0.95)
    p_values: list[float] = []
    widths: list[float] = []

    for look in range(1, 81):
        snapshot = monitor.update(normal_batch(rng, 25))
        p_values.append(snapshot.p_value)
        widths.append(snapshot.confidence_interval.half_width)

    check(len(p_values) == 80, "80 batch outputs were produced")
    check(all(0.0 <= p <= 1.0 for p in p_values), "all p-values are in [0, 1]")
    check(
        all(current <= previous + 1e-15
            for previous, current in zip(p_values, p_values[1:])),
        "p-values are monotone non-increasing",
    )
    check(all(math.isfinite(width) and width > 0.0 for width in widths),
          "ordinary intervals have finite positive widths")
    first_quarter = sum(widths[:20]) / 20
    last_quarter = sum(widths[-20:]) / 20
    check(widths[-1] < widths[0],
          f"final width {widths[-1]:.6f} < first width {widths[0]:.6f}")
    check(last_quarter < first_quarter,
          f"late mean width {last_quarter:.6f} < early mean {first_quarter:.6f}")


def check_affine_covariance() -> None:
    print("\n[2] Translation and positive-scale covariance")
    integer_values = list(range(-8, 12))
    original = sm.SequentialMonitor(0.95, null_value=0)
    original_snapshot = original.update(integer_values)

    scale, shift = 100, 37
    transformed = [scale * value + shift for value in integer_values]
    transformed_monitor = sm.SequentialMonitor(0.95, null_value=shift)
    transformed_snapshot = transformed_monitor.update(transformed)
    old_interval = original_snapshot.confidence_interval
    new_interval = transformed_snapshot.confidence_interval

    check(
        original_snapshot.p_value == transformed_snapshot.p_value,
        "integer affine transform leaves sequential p exactly unchanged",
    )
    check(
        math.isclose(new_interval.center,
                     scale * old_interval.center + shift,
                     rel_tol=1e-12, abs_tol=1e-10),
        "CI center translates and scales exactly to floating tolerance",
    )
    check(
        math.isclose(new_interval.half_width,
                     scale * old_interval.half_width,
                     rel_tol=1e-12, abs_tol=1e-10),
        "CI half-width is positively homogeneous to floating tolerance",
    )

    rng = random.Random(424242)
    float_values = [rng.gauss(1.0, 2.0) for _ in range(300)]
    float_original = sm.SequentialMonitor(0.95, null_value=1.0)
    float_old = float_original.update(float_values)
    float_scale, float_shift = 1.25, 0.5
    float_transformed = [
        float_scale * value + float_shift for value in float_values
    ]
    float_transformed_monitor = sm.SequentialMonitor(
        0.95, null_value=float_scale * 1.0 + float_shift
    )
    float_new = float_transformed_monitor.update(float_transformed)
    check(
        math.isclose(float_new.p_value, float_old.p_value,
                     rel_tol=1e-12, abs_tol=1e-12),
        "float affine transform preserves significance within 1e-12",
    )
    check(
        math.isclose(
            float_new.confidence_interval.half_width,
            float_scale * float_old.confidence_interval.half_width,
            rel_tol=1e-12, abs_tol=1e-12,
        ),
        "float scale covariance holds within 1e-12",
    )


def check_permutation_and_merge() -> None:
    print("\n[3] Permutation and tree-shard merge equivalence")
    rng = random.Random(909090)
    data = [rng.gauss(0.0, 1.0) for _ in range(1200)]
    shard_size = 240
    shards = []
    for index in range(5):
        monitor = sm.SequentialMonitor(name=f"shard-{index}")
        monitor.update(data[index * shard_size:(index + 1) * shard_size])
        shards.append(monitor)

    merge_states = []
    for order in permutations(range(5)):
        merged = shards[order[0]]
        for index in order[1:]:
            merged = merged.merge(shards[index])
        merge_states.append(merged.to_state_dict())
    check(all(state == merge_states[0] for state in merge_states[1:]),
          "all 120 shard merge orders produce identical state")

    first, second, third, fourth, fifth = shards
    trees = [
        first.merge(second).merge(third).merge(fourth).merge(fifth),
        first.merge(second).merge(third.merge(fourth).merge(fifth)),
        (first.merge(second)).merge(third.merge(fourth).merge(fifth)),
        first.merge(second.merge(third).merge(fourth).merge(fifth)),
    ]
    baseline = trees[0].snapshot().as_dict()
    check(all(tree.snapshot().as_dict() == baseline for tree in trees[1:]),
          "different tree shapes produce identical snapshots")

    shuffled = data[:]
    random.Random(13579).shuffle(shuffled)
    ordered = sm.SequentialMonitor()
    permuted = sm.SequentialMonitor()
    ordered.update(data)
    permuted.update(shuffled)
    check(ordered.to_state_dict() == permuted.to_state_dict(),
          "sample permutation gives exact aggregate state equality")
    check(ordered.snapshot().as_dict() == permuted.snapshot().as_dict(),
          "sample permutation gives exact snapshot equality")

    encoded = json.dumps(ordered.to_state_dict())
    restored = sm.SequentialMonitor.from_state_dict(json.loads(encoded))
    check(restored.to_state_dict() == ordered.to_state_dict(),
          "state dict JSON round-trip is exact")


def check_edge_cases() -> None:
    print("\n[4] Zero variance, single sample, and invalid levels")
    single = sm.SequentialMonitor()
    snapshot = single.update([7.0])
    check(snapshot.p_value == 1.0, "single sample returns deterministic p=1")
    check(snapshot.confidence_interval.half_width == 0.0,
          "single sample returns deterministic point boundary")

    constant_null = sm.SequentialMonitor(null_value=3.0)
    snapshot = constant_null.update([3.0] * 12)
    check(snapshot.p_value == 1.0 and snapshot.confidence_interval.half_width == 0.0,
          "zero-variance null series returns p=1 and point interval")

    constant_alternative = sm.SequentialMonitor(null_value=0.0)
    snapshot = constant_alternative.update([3.0] * 12)
    check(snapshot.p_value == 0.0,
          "zero-variance fixed offset returns deterministic p=0")
    check(snapshot.confidence_interval.lower == 3.0
          and snapshot.confidence_interval.upper == 3.0,
          "zero-variance interval is the deterministic point estimate")

    for level in (0.0, -2.0, 1.0, 1.25, float("nan"), None):
        first = sm.SequentialMonitor(confidence_level=level)
        second = sm.SequentialMonitor(confidence_level=level)
        first.update([1.0, 2.0, 4.0])
        second.update([1.0, 2.0, 4.0])
        check(first.snapshot().as_dict() == second.snapshot().as_dict(),
              f"invalid confidence level {level!r} is deterministic")

    try:
        sm.SequentialMonitor(confidence_level=1.2, strict_confidence=True)
    except ValueError:
        check(True, "strict mode rejects invalid confidence level")
    else:
        raise AssertionError("strict mode should reject confidence_level=1.2")

    large_batch = sm.SequentialMonitor()
    large_batch.update([float(i % 7) for i in range(10000)])
    state = large_batch.to_state_dict()
    check("samples" not in state and len(state["moments"]) == 3,
          "state stores only constant-size sufficient statistics")
    check(large_batch.moments.count == 10000,
          "10,000 samples are accounted for without retaining them")


def simulate_single_arm_type1(
    trials: int, batches: int, batch_size: int, alpha: float, seed: int
) -> float:
    print(f"\n[5] Single-arm null early-stop simulation: "
          f"trials={trials}, looks={batches}, batch={batch_size}")
    rng = random.Random(seed)
    rejections = 0
    crossing_look_counts: dict[int, int] = {}

    for _ in range(trials):
        monitor = sm.SequentialMonitor(alpha=alpha)
        for look in range(1, batches + 1):
            snapshot = monitor.update(normal_batch(rng, batch_size))
            if snapshot.p_value <= alpha:
                rejections += 1
                crossing_look_counts[look] = crossing_look_counts.get(look, 0) + 1
                break

    rate = rejections / trials
    theoretical_union_bound = alpha * monitor.look_allocation_mass * (
        1.0 - 1.0 / (batches + 1)
    )
    print(f"  observed global false-stop rate = {rate:.6f} "
          f"({rejections}/{trials})")
    print(f"  finite-look union-bound budget   <= {theoretical_union_bound:.6f}")
    print(f"  earliest crossings: "
          f"{sorted(crossing_look_counts.items())[:8]}")
    check(rate <= alpha + 1e-12,
          f"global type-I rate {rate:.6f} <= nominal alpha {alpha:.3f}")
    check(rate <= theoretical_union_bound + 0.02,
          "empirical rate is consistent with conservative union calibration")
    return rate


def simulate_random_stop(
    trials: int, batches: int, batch_size: int, alpha: float, seed: int
) -> float:
    print(f"\n[6] Random independent peek/stop simulation: trials={trials}")
    rng = random.Random(seed)
    rejections = 0
    for _ in range(trials):
        stop_look = rng.randint(1, batches)
        monitor = sm.SequentialMonitor(alpha=alpha)
        for _ in range(stop_look):
            monitor.update(normal_batch(rng, batch_size))
        if monitor.p_value <= alpha:
            rejections += 1
    rate = rejections / trials
    print(f"  random-stop false rate = {rate:.6f} ({rejections}/{trials})")
    check(rate <= alpha + 1e-12,
          f"random-stop type-I rate {rate:.6f} <= {alpha:.3f}")
    return rate


def simulate_multi_arm_type1(
    trials: int,
    batches: int,
    batch_size: int,
    arm_count: int,
    alpha: float,
    seed: int,
) -> float:
    print(f"\n[7] {arm_count}-arm Bonferroni null simulation: trials={trials}")
    rng = random.Random(seed)
    names = [f"arm-{index}" for index in range(arm_count)]
    rejections = 0

    for _ in range(trials):
        monitor = sm.MultiArmSequentialMonitor(
            names, alpha=alpha, correction="bonferroni"
        )
        for _ in range(batches):
            batches_data = {
                name: normal_batch(rng, batch_size) for name in names
            }
            snapshot = monitor.update(batches_data)
            if snapshot.significant:
                rejections += 1
                break

    rate = rejections / trials
    bound = alpha * 0.5 * (1.0 - 1.0 / (batches + 1))
    print(f"  family-wise false-stop rate = {rate:.6f} ({rejections}/{trials})")
    print(f"  Bonferroni + union budget  <= {bound:.6f}")
    check(rate <= alpha + 1e-12,
          f"multi-arm global type-I rate {rate:.6f} <= {alpha:.3f}")
    check(rate <= bound + 0.02,
          "multi-arm rate remains within conservative corrected budget")
    return rate


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trials", type=int, default=300)
    parser.add_argument("--multi-trials", type=int, default=120)
    parser.add_argument("--batches", type=int, default=40)
    parser.add_argument("--batch-size", type=int, default=20)
    parser.add_argument("--arm-count", type=int, default=3)
    parser.add_argument("--alpha", type=float, default=0.05)
    parser.add_argument("--quick", action="store_true",
                        help="use a small fast workload")
    args = parser.parse_args()

    if args.quick:
        args.trials = 120
        args.multi_trials = 60
        args.batches = 30
        args.batch_size = 20

    print("Sequential monitor acceptance suite")
    print(f"Python module: {sm.__file__}")
    print(f"Version: {sm.__version__}")

    check_monotonic_and_width()
    check_affine_covariance()
    check_permutation_and_merge()
    check_edge_cases()
    simulate_single_arm_type1(
        args.trials, args.batches, args.batch_size, args.alpha, 20261210
    )
    simulate_random_stop(
        max(120, args.trials // 2), args.batches, args.batch_size,
        args.alpha, 314159,
    )
    simulate_multi_arm_type1(
        args.multi_trials, args.batches, args.batch_size,
        args.arm_count, args.alpha, 271828,
    )

    print("\nALL ACCEPTANCE CHECKS PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
