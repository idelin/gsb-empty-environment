"""Measure mixed-decode throughput against one-request-at-a-time execution."""

from __future__ import annotations

import argparse
import time

import torch

from paged_attention import PagedAttention, PagedKVCache


def measure(
    *,
    batch_size: int = 24,
    context_len: int = 128,
    page_size: int = 16,
    heads: int = 4,
    head_dim: int = 32,
    repeats: int = 30,
):
    torch.manual_seed(0)
    cache = PagedKVCache(
        num_blocks=batch_size * ((context_len + page_size - 1) // page_size) + 4,
        page_size=page_size,
        num_heads=heads,
        head_dim=head_dim,
    )
    attention = PagedAttention(heads, head_dim)
    ids = [cache.create_request(f"r{i}") for i in range(batch_size)]
    decode_q = torch.randn(batch_size, 1, heads, head_dim)

    for i, request_id in enumerate(ids):
        key = torch.randn(context_len, heads, head_dim)
        value = torch.randn(context_len, heads, head_dim)
        attention(
            torch.zeros(context_len, heads, head_dim),
            key,
            value,
            cache=cache,
            request_ids=[request_id],
            positions=torch.arange(context_len),
        )

    for _ in range(3):
        for i, request_id in enumerate(ids):
            attention(
                decode_q[i],
                cache=cache,
                request_ids=[request_id],
            )
        attention(
            decode_q[:, 0],
            cache=cache,
            request_ids=ids,
            query_lens=[1] * batch_size,
            positions=torch.full((batch_size,), context_len - 1),
        )

    start = time.perf_counter()
    for _ in range(repeats):
        for i, request_id in enumerate(ids):
            attention(
                decode_q[i],
                cache=cache,
                request_ids=[request_id],
            )
    baseline = time.perf_counter() - start

    start = time.perf_counter()
    for _ in range(repeats):
        attention(
            decode_q[:, 0],
            cache=cache,
            request_ids=ids,
            query_lens=[1] * batch_size,
            positions=torch.full((batch_size,), context_len - 1),
        )
    mixed = time.perf_counter() - start
    return baseline / mixed, baseline, mixed, attention.last_stats


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--batch-size", type=int, default=24)
    parser.add_argument("--context-len", type=int, default=128)
    parser.add_argument("--page-size", type=int, default=16)
    parser.add_argument("--repeats", type=int, default=30)
    parser.add_argument("--threads", type=int, default=1)
    args = parser.parse_args()
    torch.set_num_threads(args.threads)
    ratio, baseline, mixed, stats = measure(
        batch_size=args.batch_size,
        context_len=args.context_len,
        page_size=args.page_size,
        repeats=args.repeats,
    )
    print(f"batch_size={args.batch_size} context_len={args.context_len}")
    print(f"baseline={baseline:.6f}s mixed={mixed:.6f}s speedup={ratio:.2f}x")
    print(f"groups={stats}")
    if ratio < 2.5:
        raise SystemExit("mixed throughput did not reach the 2.5x acceptance floor")


if __name__ == "__main__":
    main()

