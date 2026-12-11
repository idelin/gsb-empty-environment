"""激活显存（CPU 内存）峰值追踪。

用 ``weakref.finalize`` 在张量存储真正释放时回收记账，避免强引用导致
被测张量无法释放。仅统计代码中显式 ``note`` 的激活张量，参数与输入不
计入，因而全缓存与重计算两种模式具有可比性。
"""
from __future__ import annotations

import contextvars
import threading
import weakref
from contextlib import contextmanager
from typing import Dict, Iterator, Optional

import torch


def _finalize(
    tracker: "ActivationMemoryTracker",
    epoch: int,
    numel: int,
    nbytes: int,
) -> None:
    tracker._release(epoch, numel, nbytes)


class ActivationMemoryTracker:
    """追踪当前存活激活张量的元素数/字节数及其历史峰值。"""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._live_numel = 0
        self._live_bytes = 0
        self._peak_numel = 0
        self._peak_bytes = 0
        self._max_label_numel: Dict[str, int] = {}
        self._epoch = 0

    def note(self, tensor: torch.Tensor, label: str = "activation") -> torch.Tensor:
        """登记一个激活张量；零元素张量直接返回。"""
        if not isinstance(tensor, torch.Tensor) or tensor.numel() == 0:
            return tensor
        numel = tensor.numel()
        nbytes = numel * tensor.element_size()
        with self._lock:
            self._live_numel += numel
            self._live_bytes += nbytes
            if self._live_numel > self._peak_numel:
                self._peak_numel = self._live_numel
            if self._live_bytes > self._peak_bytes:
                self._peak_bytes = self._live_bytes
            previous = self._max_label_numel.get(label, 0)
            if numel > previous:
                self._max_label_numel[label] = numel
        weakref.finalize(
            tensor, _finalize, self, self._epoch, numel, nbytes
        )
        return tensor

    def _release(self, epoch: int, numel: int, nbytes: int) -> None:
        with self._lock:
            if epoch != self._epoch:
                # 来自 reset() 之前旧纪元的回调，不再影响当前计数
                return
            self._live_numel -= numel
            self._live_bytes -= nbytes

    def reset(self) -> None:
        with self._lock:
            self._live_numel = 0
            self._live_bytes = 0
            self._peak_numel = 0
            self._peak_bytes = 0
            self._max_label_numel.clear()
            self._epoch += 1

    def snapshot(self) -> Dict[str, int]:
        with self._lock:
            return {
                "live_numel": self._live_numel,
                "live_bytes": self._live_bytes,
                "peak_numel": self._peak_numel,
                "peak_bytes": self._peak_bytes,
            }

    def max_label_numel(self, label: str) -> int:
        with self._lock:
            return self._max_label_numel.get(label, 0)


_CURRENT_TRACKER: contextvars.ContextVar[Optional[ActivationMemoryTracker]] = (
    contextvars.ContextVar("hybrid_swiglu_tracker", default=None)
)


def current_tracker() -> Optional[ActivationMemoryTracker]:
    return _CURRENT_TRACKER.get()


def note(tensor: torch.Tensor, label: str = "activation") -> torch.Tensor:
    """如果当前上下文存在追踪器，则登记该张量。"""
    tracker = _CURRENT_TRACKER.get()
    if tracker is not None:
        tracker.note(tensor, label)
    return tensor


@contextmanager
def track(tracker: ActivationMemoryTracker) -> Iterator[ActivationMemoryTracker]:
    token = _CURRENT_TRACKER.set(tracker)
    try:
        yield tracker
    finally:
        _CURRENT_TRACKER.reset(token)
