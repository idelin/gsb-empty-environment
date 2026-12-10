"""Command-line automated numerical acceptance runner.

Run with a pure-CPU Python environment that has PyTorch installed::

    python -m shard_align.verify                # curated 39 cases x 15 steps
    python -m shard_align.verify --quick         # 6 representative cases
    python -m shard_align.verify --full-grid     # exhaustive S=1..8 grid
    pytest -q                                    # same gates as pytest suite

The process exits non-zero if any measured max absolute error exceeds the
requested tolerance (default ``1e-6``).
"""

from __future__ import annotations

import argparse
import dataclasses
import sys
from dataclasses import dataclass

import torch

from .configs import FULL_GRID_CASES, STRICT_CASES, quick_cases
from .groupnorm import cross_shard_group_norm, group_norm_centralized
from .host import TOLERANCE, format_report_row, max_abs_error, run_alignment
from .partitions import (
    balanced_shard_sizes,
    group_shard_overlaps,
    normalize_group_sizes,
    segments_by_shard,
)
from .weight_standardization import (
    cross_shard_standardize_weights,
    weight_standardize_centralized,
)

KERNEL_TOL = 1e-10


@dataclass
class CheckResult:
    name: str
    max_error: float
    passed: bool
    detail: str = ""


def _split_channels(x: torch.Tensor, shard_sizes) -> list[torch.Tensor]:
    return list(x.split(list(shard_sizes), dim=1))


def check_partition_plans() -> CheckResult:
    worst = 0.0
    checked = 0
    for channels in range(8, 41):
        for num_shards in range(1, 9):
            if num_shards > channels:
                continue
            shard_sizes = tuple(balanced_shard_sizes(channels, num_shards))
            for num_groups in (2, 3, 4, 5, 8):
                if num_groups > channels:
                    continue
                group_sizes = normalize_group_sizes(channels, num_groups=num_groups)
                overlaps = group_shard_overlaps(shard_sizes, group_sizes)
                plan = segments_by_shard(shard_sizes, group_sizes)
                covered = sum(
                    overlap.length
                    for group_hits in overlaps
                    for overlap in group_hits
                )
                shard_covered = sum(
                    item.length for segments in plan for item in segments
                )
                if covered != channels or shard_covered != channels:
                    return CheckResult(
                        "partition-plans",
                        float("inf"),
                        False,
                        f"C={channels} S={num_shards} G={num_groups} cover "
                        f"groups={covered} shards={shard_covered}",
                    )
                checked += 1
    return CheckResult(
        "partition-plans", worst, True, f"{checked} (C,S,G) plans partition exactly"
    )


def check_groupnorm_kernel() -> CheckResult:
    generator = torch.Generator(device="cpu").manual_seed(424242)
    grid = [
        (8, (4, 4), 3),
        (10, (3, 3, 2, 2), 5),
        (12, (4, 4, 4), 4),
        (16, (5, 5, 6), 3),
        (24, (3,) * 8, 8),
        (32, (8, 8, 8, 8), 8),
    ]
    worst = 0.0
    for channels, group_sizes, num_shards in grid:
        shard_sizes = tuple(balanced_shard_sizes(channels, num_shards))
        x = torch.randn(2, channels, 8, 8, generator=generator, dtype=torch.float64)
        weight = torch.randn(channels, generator=generator, dtype=torch.float64)
        bias = torch.randn(channels, generator=generator, dtype=torch.float64)
        reference = group_norm_centralized(
            x, weight, bias, group_sizes=group_sizes, eps=1e-5
        )
        x_shards = _split_channels(x, shard_sizes)
        w_shards = [
            weight[start:end]
            for start, end in _ranges(shard_sizes)
        ]
        b_shards = [bias[start:end] for start, end in _ranges(shard_sizes)]
        sharded = torch.cat(
            cross_shard_group_norm(
                x_shards,
                w_shards,
                b_shards,
                shard_sizes=shard_sizes,
                group_sizes=group_sizes,
                eps=1e-5,
            ),
            dim=1,
        )
        worst = max(worst, max_abs_error(reference, sharded))
    return CheckResult(
        "groupnorm-kernel",
        worst,
        worst <= KERNEL_TOL,
        f"6 straddling configs, fp64 kernel gate {KERNEL_TOL:.0e}",
    )


def check_weight_standardization_kernel() -> CheckResult:
    generator = torch.Generator(device="cpu").manual_seed(999983)
    grid = [
        (8, 3),
        (10, 5),
        (16, 3),
        (24, 7),
        (32, 8),
    ]
    out_channels = 8
    worst = 0.0
    for channels, num_shards in grid:
        shard_sizes = tuple(balanced_shard_sizes(channels, num_shards))
        weight = torch.randn(
            out_channels, channels, 3, 3, generator=generator, dtype=torch.float64
        )
        reference = weight_standardize_centralized(weight, eps=1e-5)
        weight_shards = [
            weight[:, start:end, :, :] for start, end in _ranges(shard_sizes)
        ]
        standardized_shards = cross_shard_standardize_weights(
            weight_shards, eps=1e-5
        )
        sharded = torch.cat(standardized_shards, dim=1)
        worst = max(worst, max_abs_error(reference, sharded))
    return CheckResult(
        "weight-standardization-kernel",
        worst,
        worst <= KERNEL_TOL,
        f"5 input-channel-shard configs, fp64 kernel gate {KERNEL_TOL:.0e}",
    )


def _ranges(sizes) -> list[tuple[int, int]]:
    ranges: list[tuple[int, int]] = []
    start = 0
    for size in sizes:
        ranges.append((start, start + int(size)))
        start += int(size)
    return ranges


def run_kernel_checks() -> list[CheckResult]:
    return [
        check_partition_plans(),
        check_groupnorm_kernel(),
        check_weight_standardization_kernel(),
    ]


def _select_cases(args: argparse.Namespace):
    if args.full_grid:
        cases = list(FULL_GRID_CASES)
    elif args.quick:
        cases = list(quick_cases())
    else:
        cases = list(STRICT_CASES)
    dtype = getattr(torch, args.dtype)
    if dtype is not torch.float64:
        cases = [dataclasses.replace(case, dtype=dtype) for case in cases]
    return cases


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Cross-shard GN/WS alignment numerical acceptance runner"
    )
    parser.add_argument(
        "--quick", action="store_true", help="run 6 representative 15-step cases"
    )
    parser.add_argument(
        "--full-grid",
        action="store_true",
        help="run the exhaustive S=1..8 x partition grid (128 single-trajectory "
        "cases; each still trains 15 steps)",
    )
    parser.add_argument(
        "--tol",
        type=float,
        default=TOLERANCE,
        help="max-abs-error gate (default: 1e-6)",
    )
    parser.add_argument(
        "--dtype",
        choices=("float64", "float32"),
        default="float64",
        help="tensor dtype for the comparison (contract gate is validated in fp64)",
    )
    parser.add_argument(
        "--skip-kernel-checks",
        action="store_true",
        help="skip the fast kernel-level alignment checks",
    )
    args = parser.parse_args(argv)

    torch.set_num_threads(max(1, torch.get_num_threads()))
    print("=" * 78)
    print("Cross-shard GroupNorm / Weight Standardization alignment suite")
    print(f"torch={torch.__version__}  dtype={args.dtype}  tolerance={args.tol:.0e}")
    print("=" * 78)

    kernel_results: list[CheckResult] = []
    if not args.skip_kernel_checks:
        kernel_results = run_kernel_checks()
        print("\n[kernel checks]")
        for result in kernel_results:
            mark = "PASS" if result.passed else "FAIL"
            print(
                f"  {mark}  {result.name:<32} "
                f"max_err={result.max_error:.3e}  {result.detail}"
            )

    cases = _select_cases(args)
    print(f"\n[15-step training alignment] {len(cases)} cases")
    reports = []
    failures = 0
    for index, case in enumerate(cases, start=1):
        report = run_alignment(case, tolerance=args.tol)
        reports.append(report)
        row = format_report_row(report)
        if not report.passed(args.tol):
            failures += 1
        print(f"  [{index:>3}/{len(cases)}] {row}")

    worst_overall = max((report.max_total for report in reports), default=0.0)
    kernel_failed = any(not result.passed for result in kernel_results)
    print("\n" + "=" * 78)
    print(
        f"cases={len(cases)} failures={failures} "
        f"worst_max_abs_error={worst_overall:.6e} "
        f"kernel_checks={'OK' if not kernel_failed else 'FAILED'}"
    )
    if failures == 0 and not kernel_failed:
        print(f"ACCEPTANCE PASSED: all errors <= {args.tol:.0e}")
        return 0
    print(f"ACCEPTANCE FAILED: {failures} trajectory case(s), kernel_failed={kernel_failed}")
    return 1


if __name__ == "__main__":
    sys.exit(main())
