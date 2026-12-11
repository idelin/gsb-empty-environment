"""纯 CPU 混合并行 SwiGLU 门控前馈组件（仅依赖 PyTorch）。"""
from __future__ import annotations

from .functional import (
    FullCacheSwiGLUFunction,
    RecomputeSwiGLUFunction,
    swiglu_forward_fullcache,
    swiglu_forward_streaming,
    swiglu_fullcache,
    swiglu_recompute,
)
from .memory import ActivationMemoryTracker, track
from .mesh import VirtualMesh, all_reduce_sum
from .metrics import TOLERANCE, assert_tight, error_report, format_report
from .module import (
    HybridParallelSwiGLU,
    ShardCell,
    SwiGLUFFN,
)
from .partition import balanced_partition, gather_dim, split_dim

__all__ = [
    "FullCacheSwiGLUFunction",
    "RecomputeSwiGLUFunction",
    "ActivationMemoryTracker",
    "HybridParallelSwiGLU",
    "ShardCell",
    "SwiGLUFFN",
    "TOLERANCE",
    "VirtualMesh",
    "assert_tight",
    "balanced_partition",
    "error_report",
    "format_report",
    "gather_dim",
    "split_dim",
    "swiglu_forward_fullcache",
    "swiglu_forward_streaming",
    "swiglu_fullcache",
    "swiglu_recompute",
    "track",
    "all_reduce_sum",
]
