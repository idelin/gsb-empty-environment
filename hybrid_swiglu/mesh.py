"""进程内虚拟并行网格与集合通信模拟。

用单进程张量列表精确模拟 ``TP x SP`` 个 rank 的集合通信语义：

* 张量并行（TP）：列切分（gate/up）输出前向 all-reduce、行切分（down）
  输入梯度前向 all-reduce，以及行切分权重梯度跨 TP all-reduce；
* 序列并行（SP）：仅沿序列维 shard 输入，列切分权重梯度跨 SP all-reduce。

真实分布式场景下把下列原语替换为 ``torch.distributed.all_reduce``、
``all_gather`` 等即可，数学语义保持不变。
"""
from __future__ import annotations

from dataclasses import dataclass
from typing import List, Sequence

import torch


@dataclass(frozen=True)
class VirtualMesh:
    """``tp_size * sp_size`` 个虚拟 rank 的逻辑网格。"""

    tp_size: int
    sp_size: int

    def __post_init__(self) -> None:
        if self.tp_size <= 0 or self.sp_size <= 0:
            raise ValueError("tp_size / sp_size 必须为正整数")

    @property
    def world_size(self) -> int:
        return self.tp_size * self.sp_size

    def coords(self) -> List[tuple[int, int]]:
        return [
            (sp_rank, tp_rank)
            for sp_rank in range(self.sp_size)
            for tp_rank in range(self.tp_size)
        ]

    def rank(self, sp_rank: int, tp_rank: int) -> int:
        return sp_rank * self.tp_size + tp_rank

    def tp_group(self, sp_rank: int) -> List[int]:
        return [self.rank(sp_rank, tp_rank) for tp_rank in range(self.tp_size)]

    def sp_group(self, tp_rank: int) -> List[int]:
        return [self.rank(sp_rank, tp_rank) for sp_rank in range(self.sp_size)]


def all_reduce_sum(tensors: Sequence[torch.Tensor]) -> torch.Tensor:
    """模拟组内 all-reduce(sum)：每个成员都得到相同的求和结果。"""
    if not tensors:
        raise ValueError("all_reduce_sum 需要至少一个张量")
    target_shape = tensors[0].shape
    for tensor in tensors[1:]:
        if tensor.shape != target_shape:
            raise ValueError("all-reduce 成员张量形状必须一致")
    return torch.stack(list(tensors), dim=0).sum(dim=0)


def all_reduce_like(tensors: Sequence[torch.Tensor]) -> List[torch.Tensor]:
    """组内每个 rank 都返回同一份 all-reduce 结果（拷贝以隔离写操作）。"""
    reduced = all_reduce_sum(tensors)
    return [reduced.clone() for _ in tensors]
