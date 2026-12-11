#!/usr/bin/env python3
"""CPU throughput / memory-shape smoke benchmark for the sharded kernel.

Compares the cross-shard tiled kernel against the dense whole-sequence
reference at a size where the reference still fits, and runs a larger
windowed case that would materialise an ``S x S`` matrix in the oracle but is
cheap for the sharded block kernel.

Usage:
    python benchmark_shard_attention.py [--quick]
"""

from __future__ import annotations

import argparse
import time

import torch

from cross_shard_anchor_swa import (
    cross_shard_anchor_sliding_window_attention as sharded,
    whole_sequence_anchor_sliding_window_attention as reference,
)


def timed(fn, repeats: int = 3) -> float:
    fn()  # warm-up / lazy init
    start = time.perf_counter()
    result = None
    for _ in range(repeats):
        result = fn()
    return (time.perf_counter() - start) / repeats, result


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--quick", action="store_true")
    args = parser.parse_args()

    torch.manual_seed(0)
    torch.set_grad_enabled(False)
    print(f"torch={torch.__version__}, threads={torch.get_num_threads()}")

    small_s = 512 if args.quick else 1024
    batch, heads, dim, anchor, window = 1, 8, 64, 8, 128
    q = torch.randn(batch, heads, small_s, dim)
    k = torch.randn(batch, heads, small_s, dim)
    v = torch.randn(batch, heads, small_s, dim)

    ref_time, ref_out = timed(lambda: reference(q, k, v, anchor, window))
    shard_time, shard_out = timed(
        lambda: sharded(
            q,
            k,
            v,
            anchor,
            window,
            shard_size=128,
            q_block=64,
            kv_block=128,
        )
    )
    diff = (ref_out - shard_out).abs().max().item()
    print(
        f"S={small_s}: dense-reference {ref_time*1e3:8.2f} ms | "
        f"sharded-block {shard_time*1e3:8.2f} ms | max|out diff|={diff:.2e}"
    )

    large_s = 4096 if args.quick else 16384
    ql = torch.randn(batch, heads, large_s, dim)
    kl = torch.randn(batch, heads, large_s, dim)
    vl = torch.randn(batch, heads, large_s, dim)
    observed = []
    large_time, large_out = timed(
        lambda: sharded(
            ql,
            kl,
            vl,
            anchor,
            window,
            shard_size=256,
            q_block=64,
            kv_block=128,
            tile_observer=observed.append,
        ),
        repeats=1,
    )
    max_tile = max(event["max_score_per_head"] for event in observed)
    dense_matrix_elements = batch * heads * large_s * large_s
    print(
        f"S={large_s}: sharded {large_time*1e3:8.2f} ms | output={tuple(large_out.shape)} "
        f"finite={bool(torch.isfinite(large_out).all())} | "
        f"max per-head score tile={max_tile} "
        f"(q_block*kv_block={64*128}) | would-be dense score elems={dense_matrix_elements:,}"
    )


if __name__ == "__main__":
    main()
