"""L=4000 环形分块注意力与稠密参考的耗时/内存对照。

运行：``python -m benchmarks.bench_4000``

默认 float32；可用环境变量覆盖：
``BENCH_DTYPE=float64 BENCH_WAYS=8 BENCH_SEQ=4000 python -m benchmarks.bench_4000``
"""

from __future__ import annotations

import os
import time

import torch

from ring_attention import (
    ScoreAllocationMonitor,
    attach_monitor,
    dense_reference_attention,
    ring_attention,
)


def _time_call(fn, warmup: int = 1, repeat: int = 3) -> float:
    for _ in range(warmup):
        fn()
    starts = [time.perf_counter()]
    for _ in range(repeat):
        fn()
        starts.append(time.perf_counter())
    deltas = [b - a for a, b in zip(starts[:-1], starts[1:])]
    return min(deltas)


def main() -> None:
    torch.set_num_threads(max(1, os.cpu_count() or 1))
    seq = int(os.environ.get("BENCH_SEQ", "4000"))
    ways = int(os.environ.get("BENCH_WAYS", "8"))
    dtype = getattr(torch, os.environ.get("BENCH_DTYPE", "float32"))
    batch, heads, dim = 1, 2, 32
    assert seq % ways == 0, "基准默认使用均匀切分"
    splits = [seq // ways] * ways

    gen = torch.Generator().manual_seed(2026)
    q = torch.randn(batch, heads, seq, dim, generator=gen, dtype=dtype)
    k = torch.randn(batch, heads, seq, dim, generator=gen, dtype=dtype)
    v = torch.randn(batch, heads, seq, dim, generator=gen, dtype=dtype)

    monitor = ScoreAllocationMonitor()
    attach_monitor(monitor)

    def ring_step():
        qr = q.clone().requires_grad_(True)
        kr = k.clone().requires_grad_(True)
        vr = v.clone().requires_grad_(True)
        out = ring_attention(qr, kr, vr, splits, causal=True)
        out.sum().backward()
        return out, qr.grad, kr.grad, vr.grad

    def dense_step():
        qr = q.clone().requires_grad_(True)
        kr = k.clone().requires_grad_(True)
        vr = v.clone().requires_grad_(True)
        out = dense_reference_attention(qr, kr, vr, causal=True)
        out.sum().backward()
        return out, qr.grad, kr.grad, vr.grad

    ring_out, ring_dq, ring_dk, ring_dv = ring_step()
    dense_out, dense_dq, dense_dk, dense_dv = dense_step()

    ring_seconds = _time_call(ring_step)
    dense_seconds = _time_call(dense_step)
    attach_monitor(None)

    max_block = max(splits)
    allowed_peak = batch * heads * max_block * max_block
    finite = all(
        torch.isfinite(t).all()
        for t in (ring_out, ring_dq, ring_dk, ring_dv)
    )
    fwd_atol = (ring_out - dense_out).abs().max().item()
    dq_atol = (ring_dq - dense_dq).abs().max().item()

    print("=" * 64)
    print(f"L={seq} ways={ways} dtype={dtype} B={batch} H={heads} D={dim}")
    print(f"环形前向+反向最佳耗时 : {ring_seconds:.4f} s")
    print(f"稠密前向+反向最佳耗时 : {dense_seconds:.4f} s")
    print(f"环形/稠密耗时比       : {ring_seconds / dense_seconds:.2f}x")
    print(f"打分峰值 numel        : {monitor.peak_numel}")
    print(f"单块允许上限 numel    : {allowed_peak}")
    print(f"峰值形状              : {monitor.peak_shape}")
    print(f"全部有限值            : {bool(finite)}")
    print(f"前向最大绝对误差      : {fwd_atol:.3e}")
    print(f"dQ 最大绝对误差       : {dq_atol:.3e}")
    print("=" * 64)

    assert monitor.peak_numel <= allowed_peak
    assert finite


if __name__ == "__main__":
    main()
