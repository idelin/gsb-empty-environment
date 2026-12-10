#!/usr/bin/env python3
"""Standalone equivalence, memory-quota, and performance check.

Example:

    python benchmark_cross_shard.py --n 8192 --d 128 --classes 2048 \
        --shards 8 --chunk-size 1024 --repeats 7

The script compares the bounded sharded component with the materialized
single-path global reference and measures median end-to-end
mining + loss + backward time.
"""

from __future__ import annotations

import argparse
import random
import resource
import statistics
import time

import torch

import cross_shard_metric as csm


def make_batch(n: int, dim: int, classes: int, seed: int):
    generator = torch.Generator().manual_seed(seed)
    embeddings = torch.randn(n, dim, generator=generator, dtype=torch.float32)
    labels = torch.arange(n, dtype=torch.long) % int(classes)
    return embeddings, labels


def make_cuts(n: int, shard_count: int, seed: int) -> list[int]:
    if shard_count > n:
        raise ValueError("shard count cannot exceed batch size")
    rng = random.Random(seed)
    cuts = [1] * shard_count
    for _ in range(n - shard_count):
        cuts[rng.randrange(shard_count)] += 1
    return cuts


def median_time(function, warmup: int, repeats: int) -> tuple[float, float]:
    for _ in range(warmup):
        function()
    samples = []
    for _ in range(repeats):
        start = time.perf_counter()
        function()
        samples.append(time.perf_counter() - start)
    return statistics.median(samples), min(samples)


def correctness_check(args) -> None:
    n = min(args.check_n, args.n)
    x, y = make_batch(n, args.dim, min(args.classes, n), seed=args.seed + 1000)
    ref_x = x.clone().requires_grad_(True)
    ref_loss, ref_result = csm.global_reference_triplet_loss(
        ref_x,
        y,
        margin=args.margin,
        metric=args.metric,
        mining=args.mining,
        semi_margin=args.semi_margin,
        return_result=True,
    )
    ref_loss.backward()

    cuts = make_cuts(n, min(args.shards, n), seed=args.seed + 2000)
    shard_x = [x[start : start + size].clone().requires_grad_(True) for start, size in _ranges(cuts)]
    shard_y = [y[start : start + size].clone() for start, size in _ranges(cuts)]
    criterion = csm.CrossShardTripletLoss(
        margin=args.margin,
        metric=args.metric,
        mining=args.mining,
        chunk_size=args.chunk_size,
        memory_limit_bytes=args.memory_limit_bytes,
        semi_margin=args.semi_margin,
    )
    loss, result = criterion(shard_x, shard_y, return_mining=True)
    loss.backward()
    shard_grad = torch.cat([tensor.grad for tensor in shard_x], dim=0)

    torch.testing.assert_close(loss, ref_loss, rtol=3e-6, atol=3e-6)
    torch.testing.assert_close(shard_grad, ref_x.grad, rtol=3e-6, atol=3e-6)
    assert result.anchor_indices.tolist() == ref_result.anchor_indices.tolist()
    assert result.positive_indices.tolist() == ref_result.positive_indices.tolist()
    assert result.negative_indices.tolist() == ref_result.negative_indices.tolist()
    assert torch.isfinite(loss) and torch.isfinite(shard_grad).all()
    print(
        f"correctness: loss={float(loss):.12g} "
        f"max_grad_error={float((shard_grad - ref_x.grad).abs().max()):.3e} "
        f"triplets={result.triplet_count}"
    )


def _ranges(cuts: list[int]):
    start = 0
    for size in cuts:
        yield start, size
        start += size


def benchmark(args) -> None:
    x, y = make_batch(args.n, args.dim, args.classes, seed=args.seed)
    cuts = make_cuts(args.n, args.shards, seed=args.seed + 7)
    shard_x = [x[start : start + size].clone().requires_grad_(True) for start, size in _ranges(cuts)]
    shard_y = [y[start : start + size].clone() for start, size in _ranges(cuts)]

    ref_x = x.clone().requires_grad_(True)

    def baseline_step():
        ref_x.grad = None
        loss, _ = csm.global_reference_triplet_loss(
            ref_x,
            y,
            margin=args.margin,
            metric=args.metric,
            mining=args.mining,
            return_result=True,
        )
        loss.backward()
        return loss

    criterion = csm.CrossShardTripletLoss(
        margin=args.margin,
        metric=args.metric,
        mining=args.mining,
        chunk_size=args.chunk_size,
        memory_limit_bytes=args.memory_limit_bytes,
        semi_margin=args.semi_margin,
    )

    def sharded_step():
        for tensor in shard_x:
            tensor.grad = None
        loss, _ = criterion(shard_x, shard_y, return_mining=True)
        loss.backward()
        return loss

    baseline_median, baseline_min = median_time(baseline_step, args.warmup, args.repeats)
    shard_median, shard_min = median_time(sharded_step, args.warmup, args.repeats)
    ratio = shard_median / baseline_median
    peak_elements = criterion.miner.peak_block_elements
    expected_budget = args.chunk_size * args.chunk_size
    if args.memory_limit_bytes is not None:
        expected_budget = min(expected_budget, args.memory_limit_bytes // x.dtype.itemsize)
    max_rss_kb = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss

    print(
        "benchmark: "
        f"n={args.n} d={args.dim} classes={args.classes} shards={args.shards} "
        f"metric={args.metric} chunk={args.chunk_size}"
    )
    print(
        f"baseline median={baseline_median * 1000:.2f} ms min={baseline_min * 1000:.2f} ms; "
        f"sharded median={shard_median * 1000:.2f} ms min={shard_min * 1000:.2f} ms; "
        f"ratio={ratio:.4f}"
    )
    print(
        f"memory: peak_distance_block_elements={peak_elements} budget={expected_budget} "
        f"max_rss={max_rss_kb} (platform units)"
    )
    if peak_elements > expected_budget:
        raise AssertionError("distance block exceeded the configured chunk quota")
    if ratio > args.max_ratio:
        message = f"performance ratio {ratio:.4f} exceeds {args.max_ratio}"
        if args.strict_performance:
            raise AssertionError(message)
        print(f"WARNING: {message}")
    else:
        print(f"performance: PASS (ratio <= {args.max_ratio})")


def parse_args():
    parser = argparse.ArgumentParser()
    parser.add_argument("--n", type=int, default=8192)
    parser.add_argument("--d", type=int, default=128)
    parser.add_argument("--classes", type=int, default=2048)
    parser.add_argument("--shards", type=int, default=8)
    parser.add_argument("--chunk-size", type=int, default=1024)
    parser.add_argument("--memory-limit-bytes", type=int, default=None)
    parser.add_argument("--repeats", type=int, default=7)
    parser.add_argument("--warmup", type=int, default=2)
    parser.add_argument("--check-n", type=int, default=512)
    parser.add_argument("--seed", type=int, default=20261210)
    parser.add_argument("--margin", type=float, default=1.0)
    parser.add_argument("--semi-margin", type=float, default=0.2)
    parser.add_argument("--metric", choices=list(csm._VALID_METRICS), default="euclidean")
    parser.add_argument("--mining", choices=list(csm._HARD_MODES + csm._SEMI_MODES + csm._BOTH_MODES), default="hard")
    parser.add_argument("--max-ratio", type=float, default=1.6)
    parser.add_argument(
        "--strict-performance",
        action=argparse.BooleanOptionalAction,
        default=True,
        help="Fail if the median sharded/global time ratio exceeds --max-ratio",
    )
    parser.add_argument("--skip-correctness", action="store_true")
    return parser.parse_args()


def main():
    args = parse_args()
    torch.manual_seed(args.seed)
    if not args.skip_correctness:
        correctness_check(args)
    benchmark(args)


if __name__ == "__main__":
    main()
