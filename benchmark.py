"""命令行基准：误差校验、重计算内存收益与块级批处理吞吐。

用法::

    python benchmark.py --tokens 1024 --hidden-size 128 \
        --intermediate-size 256 --tp-size 4 --sp-size 3 --block-size 64
"""
from __future__ import annotations

import argparse
import time

import torch

from hybrid_swiglu import (
    ActivationMemoryTracker,
    HybridParallelSwiGLU,
    SwiGLUFFN,
    track,
)
from hybrid_swiglu.metrics import assert_tight, format_report


def _benchmark(args: argparse.Namespace) -> None:
    torch.manual_seed(args.seed)
    reference = SwiGLUFFN(args.hidden_size, args.intermediate_size)
    x = torch.randn(args.tokens, args.hidden_size, requires_grad=True)
    grad_out = torch.randn(args.tokens, args.hidden_size)

    print(
        f"配置: tokens={args.tokens} hidden={args.hidden_size} "
        f"intermediate={args.intermediate_size} tp={args.tp_size} "
        f"sp={args.sp_size} block={args.block_size}"
    )

    reference.zero_grad(set_to_none=True)
    y_ref = reference(x)
    y_ref.backward(grad_out)

    for recompute in (False, True):
        model = HybridParallelSwiGLU(
            args.hidden_size,
            args.intermediate_size,
            tp_size=args.tp_size,
            sp_size=args.sp_size,
            block_size=args.block_size,
            recompute=recompute,
        )
        model.load_from_reference(reference)
        tracker = ActivationMemoryTracker()
        x.grad = None

        # 预热
        y_warm = model(x)
        y_warm.backward(grad_out)

        model.zero_grad(set_to_none=True)
        tracker.reset()
        start = time.perf_counter()
        with track(tracker):
            y = model(x)
            y.backward(grad_out)
        elapsed = time.perf_counter() - start

        reports = [
            assert_tight(y, y_ref, "output"),
            assert_tight(model.input_grad(), x.grad, "input_grad"),
        ]
        mode = "recompute" if recompute else "fullcache"
        peak = tracker.snapshot()
        print(f"\n[{mode}] 耗时={elapsed * 1000:.2f} ms")
        print(
            f"[{mode}] 峰值激活: {peak['peak_numel']} 元素 / "
            f"{peak['peak_bytes']} 字节"
        )
        for name, report in zip(("output", "input_grad"), reports):
            print("  " + format_report(name, report))


def _parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tokens", type=int, default=1024)
    parser.add_argument("--hidden-size", type=int, default=128)
    parser.add_argument("--intermediate-size", type=int, default=256)
    parser.add_argument("--tp-size", type=int, default=2)
    parser.add_argument("--sp-size", type=int, default=2)
    parser.add_argument("--block-size", type=int, default=64)
    parser.add_argument("--seed", type=int, default=0)
    return parser.parse_args()


if __name__ == "__main__":
    _benchmark(_parse_args())
