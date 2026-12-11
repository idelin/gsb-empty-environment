"""最小冒烟脚本：有 PyTorch 环境时执行 ``python smoke_test.py``。

覆盖不可整除序列、空分片、重计算与全缓存两条路径的输出/梯度误差，
以及重计算峰值内存收益。
"""
from __future__ import annotations

import torch

from hybrid_swiglu import (
    ActivationMemoryTracker,
    HybridParallelSwiGLU,
    SwiGLUFFN,
    format_report,
    track,
)
from hybrid_swiglu.metrics import assert_tight


def main() -> None:
    torch.manual_seed(0)
    hidden_size, intermediate_size, tokens = 32, 37, 53
    reference = SwiGLUFFN(hidden_size, intermediate_size)
    x = torch.randn(tokens, hidden_size, requires_grad=True)
    grad_out = torch.randn(tokens, hidden_size)

    y_ref = reference(x)
    y_ref.backward(grad_out)

    for recompute in (False, True):
        model = HybridParallelSwiGLU(
            hidden_size,
            intermediate_size,
            tp_size=4,
            sp_size=3,
            block_size=11,
            recompute=recompute,
        )
        model.load_from_reference(reference)
        tracker = ActivationMemoryTracker()
        with track(tracker):
            y = model(x)
            y.backward(grad_out)
        mode = "recompute" if recompute else "fullcache"
        print(f"\n== {mode} ==")
        print(" " + format_report("output", assert_tight(y, y_ref, "output")))
        print(
            " "
            + format_report(
                "input_grad",
                assert_tight(model.input_grad(), x.grad, "input_grad"),
            )
        )
        weight_grads = model.weight_grads()
        for name in ("w_gate", "w_up", "w_down"):
            report = assert_tight(
                weight_grads[name],
                getattr(reference, name).grad,
                name,
            )
            print(" " + format_report(name, report))
        print(f" 峰值激活元素数: {tracker.snapshot()['peak_numel']}")

    print("\n全部误差断言通过（阈值 1e-5）。")


if __name__ == "__main__":
    main()
