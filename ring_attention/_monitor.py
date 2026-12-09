"""打分矩阵分配监控。

内核每生成一块瞬时打分矩阵都会回调 :func:`record_score_block`，
测试侧据此断言：任何打分矩阵的两个序列维都不超过最大单块尺寸，
且整轮推进中的峰值内存严格受单块约束。
"""

from __future__ import annotations

from typing import Optional, Tuple


class ScoreAllocationMonitor:
    """记录环形计算过程中出现过的打分矩阵峰值。"""

    def __init__(self) -> None:
        self.reset()

    def reset(self) -> None:
        self.peak_numel: int = 0
        self.peak_shape: Optional[Tuple[int, ...]] = None
        self.allocations: int = 0

    def record(self, shape: Tuple[int, ...], numel: int) -> None:
        self.allocations += 1
        if numel > self.peak_numel:
            self.peak_numel = numel
            self.peak_shape = tuple(shape)


_ACTIVE: Optional[ScoreAllocationMonitor] = None


def attach_monitor(monitor: Optional[ScoreAllocationMonitor]) -> None:
    global _ACTIVE
    _ACTIVE = monitor


def record_score_block(tensor) -> None:
    if _ACTIVE is not None:
        _ACTIVE.record(tuple(tensor.shape), tensor.numel())
