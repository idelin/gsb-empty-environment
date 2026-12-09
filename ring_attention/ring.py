"""环形传递（RingExchange）调度模拟器。

真实分布式训练中，每个 rank 固定持有自己的 query 分片，K/V 分片沿环在
rank 间逐跳传递；单机模拟用一个环形缓冲区表达同样的推进顺序：

* 第 ``step`` 跳，rank ``i`` 看到的是初始属于 rank ``(i - step) mod P`` 的
  K/V 分片，共推进 P 跳后每个 (query 分片, key 分片) 组合恰好相遇一次。
* 反向阶段同一条环复用，每个 K/V 分片自带 dK/dV 累加器随环流动，接收方
  把本地贡献累加进当前持有的分片累加器；P 跳后分片回到归属 rank，梯度齐全。

该类只持有 ``P`` 个单块大小的分片，不提供任何拼接成完整序列的接口。
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import List, Optional

import torch


@dataclass
class KVParcel:
    """环上流动的一个 K/V 分片及其梯度累加器。"""

    owner: int
    global_start: int
    key: torch.Tensor
    value: torch.Tensor
    grad_key: Optional[torch.Tensor] = None
    grad_value: Optional[torch.Tensor] = None

    def zero_grad(self) -> None:
        if self.grad_key is None:
            self.grad_key = torch.zeros_like(self.key)
            self.grad_value = torch.zeros_like(self.value)
        else:
            self.grad_key.zero_()
            self.grad_value.zero_()

    def accumulate(self, dk: torch.Tensor, dv: torch.Tensor) -> None:
        assert self.grad_key is not None and self.grad_value is not None
        self.grad_key.add_(dk)
        self.grad_value.add_(dv)


class RingExchange:
    """单轮环形推进的顺序缓冲区。"""

    def __init__(self, parcels: List[KVParcel]) -> None:
        if not parcels:
            raise ValueError("RingExchange 至少需要一个分片")
        self.parcels = list(parcels)
        self.world_size = len(parcels)
        self._cursor = 0

    @classmethod
    def from_shards(
        cls,
        k_shards: List[torch.Tensor],
        v_shards: List[torch.Tensor],
        offsets: List[int],
        *,
        with_grad: bool = False,
    ) -> "RingExchange":
        parcels: List[KVParcel] = []
        for owner, (k_block, v_block, start) in enumerate(
            zip(k_shards, v_shards, offsets[:-1])
        ):
            parcel = KVParcel(
                owner=owner,
                global_start=start,
                key=k_block,
                value=v_block,
            )
            if with_grad:
                parcel.zero_grad()
            parcels.append(parcel)
        return cls(parcels)

    def reset(self, *, with_grad: bool) -> None:
        self._cursor = 0
        if with_grad:
            for parcel in self.parcels:
                parcel.zero_grad()

    def advance(self) -> None:
        """推进一跳（环上每个分片移动到下一个 rank 的槽位）。"""
        self._cursor = (self._cursor + 1) % self.world_size

    def parcel_at(self, rank: int) -> KVParcel:
        """返回 rank 在当前跳数持有的分片。"""
        index = (rank - self._cursor) % self.world_size
        return self.parcels[index]

    def schedule_for_rank(self, rank: int):
        """按推进顺序产出 rank 在整轮中看到的 (step, parcel)。"""
        for step in range(self.world_size):
            index = (rank - step) % self.world_size
            yield step, self.parcels[index]

    def owned_gradients(self, owner: int):
        parcel = next(p for p in self.parcels if p.owner == owner)
        assert parcel.grad_key is not None and parcel.grad_value is not None
        return parcel.grad_key, parcel.grad_value
