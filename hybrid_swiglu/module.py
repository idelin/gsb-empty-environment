"""单机参考与混合并行 SwiGLU 门控前馈模块。

切分约定（每个虚拟 rank 上持有独立的叶子参数，真实多进程下一一对应）：

* ``W_gate`` / ``W_up``：列切分（intermediate 维），同一 SP 组内各 TP rank
  的部分输出经 all-reduce 求和，权重梯度再跨 SP 组 all-reduce；
* ``W_down``：行切分（intermediate 维），输入先做逐元素 SiLU 门控，再由
  各 TP rank 做部分矩阵乘，输出跨 TP all-reduce，权重梯度同步跨 TP 求和；
* 序列维：输入 token 沿 ``SP`` 切分，空分片由零长度矩阵乘自然处理。
"""
from __future__ import annotations

from typing import Dict, List, Optional, Sequence, Tuple

import torch
import torch.nn as nn
import torch.nn.functional as F

from .functional import swiglu_fullcache, swiglu_recompute
from .mesh import VirtualMesh, all_reduce_sum
from .partition import balanced_partition, gather_dim, split_dim


def _init_linear_weight(weight: torch.Tensor, dim: int) -> torch.Tensor:
    bound = 1.0 / max(dim, 1) ** 0.5
    with torch.no_grad():
        weight.uniform_(-bound, bound)
    return weight


class SwiGLUFFN(nn.Module):
    """单机未切分参考实现，基于原生 autograd。"""

    def __init__(self, hidden_size: int, intermediate_size: int) -> None:
        super().__init__()
        self.hidden_size = hidden_size
        self.intermediate_size = intermediate_size
        self.w_gate = nn.Parameter(
            torch.empty(intermediate_size, hidden_size)
        )
        self.w_up = nn.Parameter(
            torch.empty(intermediate_size, hidden_size)
        )
        self.w_down = nn.Parameter(
            torch.empty(hidden_size, intermediate_size)
        )
        self.reset_parameters()

    def reset_parameters(self) -> None:
        _init_linear_weight(self.w_gate, self.hidden_size)
        _init_linear_weight(self.w_up, self.hidden_size)
        _init_linear_weight(self.w_down, self.intermediate_size)

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        leading_shape = x.shape[:-1]
        flat_x = x.reshape(-1, self.hidden_size)
        gate = F.silu(flat_x @ self.w_gate.t())
        up = flat_x @ self.w_up.t()
        hidden = gate * up
        out = hidden @ self.w_down.t()
        return out.reshape(*leading_shape, self.hidden_size)


class ShardCell(nn.Module):
    """单个虚拟 rank（一个 SP 分片 x 一个 TP 分片）上持有的参数与计算。"""

    def __init__(
        self,
        hidden_size: int,
        intermediate_size: int,
        tp_size: int,
        tp_rank: int,
        block_size: int,
        recompute: bool,
    ) -> None:
        super().__init__()
        partition = balanced_partition(intermediate_size, tp_size)
        start, end = partition[tp_rank]
        self.intermediate_start = start
        self.intermediate_end = end
        self.local_intermediate = end - start
        self.block_size = block_size
        self.recompute = recompute
        self.w_gate = nn.Parameter(
            torch.empty(self.local_intermediate, hidden_size)
        )
        self.w_up = nn.Parameter(
            torch.empty(self.local_intermediate, hidden_size)
        )
        self.w_down = nn.Parameter(
            torch.empty(hidden_size, self.local_intermediate)
        )

    def forward(self, x_shard: torch.Tensor) -> torch.Tensor:
        runner = swiglu_recompute if self.recompute else swiglu_fullcache
        return runner(
            x_shard,
            self.w_gate,
            self.w_up,
            self.w_down,
            self.block_size,
        )


class HybridParallelSwiGLU(nn.Module):
    """行列混合张量并行 + 序列并行 + 可选激活重计算的 SwiGLU 模块。"""

    def __init__(
        self,
        hidden_size: int,
        intermediate_size: int,
        tp_size: int = 1,
        sp_size: int = 1,
        block_size: int = 64,
        recompute: bool = True,
    ) -> None:
        super().__init__()
        self.hidden_size = hidden_size
        self.intermediate_size = intermediate_size
        self.mesh = VirtualMesh(tp_size=tp_size, sp_size=sp_size)
        self.block_size = block_size
        self.recompute = recompute
        cells: List[List[ShardCell]] = []
        for sp_rank in range(sp_size):
            row: List[ShardCell] = []
            for tp_rank in range(tp_size):
                row.append(
                    ShardCell(
                        hidden_size,
                        intermediate_size,
                        tp_size,
                        tp_rank,
                        block_size,
                        recompute,
                    )
                )
            cells.append(row)
        self.cells = nn.ModuleList(
            [nn.ModuleList(row) for row in cells]
        )
        self._sequence_partition: Optional[List[Tuple[int, int]]] = None
        self._x_shards: Optional[List[List[torch.Tensor]]] = None

    # ------------------------------------------------------------------
    # 初始化与权重搬运
    # ------------------------------------------------------------------

    def reset_parameters(self) -> None:
        for row in self.cells:
            for cell in row:
                _init_linear_weight(cell.w_gate, self.hidden_size)
                _init_linear_weight(cell.w_up, self.hidden_size)
                _init_linear_weight(cell.w_down, self.intermediate_size)

    def load_from_reference(self, reference: SwiGLUFFN) -> None:
        """把单机参考权重按 TP 维切分并在 SP 维复制到所有虚拟 rank。"""
        gate_shards = split_dim(
            reference.w_gate.detach(), 0, self.mesh.tp_size
        )
        up_shards = split_dim(
            reference.w_up.detach(), 0, self.mesh.tp_size
        )
        down_shards = split_dim(
            reference.w_down.detach(), 1, self.mesh.tp_size
        )
        with torch.no_grad():
            for sp_rank in range(self.mesh.sp_size):
                for tp_rank in range(self.mesh.tp_size):
                    cell = self.cells[sp_rank][tp_rank]
                    cell.w_gate.copy_(gate_shards[tp_rank])
                    cell.w_up.copy_(up_shards[tp_rank])
                    cell.w_down.copy_(down_shards[tp_rank])

    # ------------------------------------------------------------------
    # 前向
    # ------------------------------------------------------------------

    def forward(
        self,
        x: torch.Tensor,
        sequence_partition: Optional[Sequence[Tuple[int, int]]] = None,
    ) -> torch.Tensor:
        leading_shape = x.shape[:-1]
        flat_x = x.reshape(-1, self.hidden_size)
        num_tokens = flat_x.shape[0]
        if sequence_partition is None:
            sequence_partition = balanced_partition(
                num_tokens, self.mesh.sp_size
            )
        self._sequence_partition = list(sequence_partition)
        token_shards = split_dim(
            flat_x, 0, self.mesh.sp_size, self._sequence_partition
        )

        x_shards: List[List[torch.Tensor]] = []
        partial_outputs: List[List[torch.Tensor]] = []
        for sp_rank in range(self.mesh.sp_size):
            sp_x: List[torch.Tensor] = []
            sp_out: List[torch.Tensor] = []
            for tp_rank in range(self.mesh.tp_size):
                x_leaf = token_shards[sp_rank].detach().clone().requires_grad_(True)
                sp_x.append(x_leaf)
                sp_out.append(self.cells[sp_rank][tp_rank](x_leaf))
            x_shards.append(sp_x)
            partial_outputs.append(sp_out)
        self._x_shards = x_shards

        gathered_chunks: List[torch.Tensor] = []
        for sp_rank in range(self.mesh.sp_size):
            reduced = all_reduce_sum(partial_outputs[sp_rank])
            gathered_chunks.append(reduced)
        flat_out = gather_dim(gathered_chunks, 0)
        return flat_out.reshape(*leading_shape, self.hidden_size)

    # ------------------------------------------------------------------
    # 反向后梯度收集
    # ------------------------------------------------------------------

    def input_grad(self) -> torch.Tensor:
        """汇总全部虚拟 rank 的输入梯度，恢复成单机形状。"""
        if self._x_shards is None or self._sequence_partition is None:
            raise RuntimeError("需要先执行 forward 再收集输入梯度")
        shard_grads: List[torch.Tensor] = []
        for sp_rank in range(self.mesh.sp_size):
            rank_grads = []
            for tp_rank in range(self.mesh.tp_size):
                grad = self._x_shards[sp_rank][tp_rank].grad
                if grad is None:
                    grad = torch.zeros_like(self._x_shards[sp_rank][tp_rank])
                rank_grads.append(grad)
            shard_grads.append(all_reduce_sum(rank_grads))
        return gather_dim(shard_grads, 0)

    def weight_grads(self) -> Dict[str, torch.Tensor]:
        """把各虚拟 rank 的分片权重梯度还原为完整权重梯度。

        gate/up 梯度先跨 SP all-reduce 再沿 intermediate 维拼接；
        down 梯度先沿 TP 拼接再跨 SP all-reduce。
        """
        gate_pieces: List[torch.Tensor] = []
        up_pieces: List[torch.Tensor] = []
        down_pieces: List[torch.Tensor] = []
        for tp_rank in range(self.mesh.tp_size):
            gate_group = [
                self.cells[sp_rank][tp_rank].w_gate.grad
                for sp_rank in range(self.mesh.sp_size)
            ]
            up_group = [
                self.cells[sp_rank][tp_rank].w_up.grad
                for sp_rank in range(self.mesh.sp_size)
            ]
            gate_group = [
                g if g is not None else torch.zeros_like(
                    self.cells[0][tp_rank].w_gate
                )
                for g in gate_group
            ]
            up_group = [
                g if g is not None else torch.zeros_like(
                    self.cells[0][tp_rank].w_up
                )
                for g in up_group
            ]
            gate_pieces.append(all_reduce_sum(gate_group))
            up_pieces.append(all_reduce_sum(up_group))
            down_group = [
                self.cells[sp_rank][tp_rank].w_down.grad
                if self.cells[sp_rank][tp_rank].w_down.grad is not None
                else torch.zeros_like(self.cells[sp_rank][tp_rank].w_down)
                for sp_rank in range(self.mesh.sp_size)
            ]
            down_pieces.append(all_reduce_sum(down_group))
        dw_gate = torch.cat(gate_pieces, dim=0)
        dw_up = torch.cat(up_pieces, dim=0)
        dw_down = torch.cat(down_pieces, dim=1)
        return {"w_gate": dw_gate, "w_up": dw_up, "w_down": dw_down}

    def zero_grad_shards(self) -> None:
        for row in self.cells:
            for cell in row:
                if cell.w_gate.grad is not None:
                    cell.w_gate.grad.zero_()
                if cell.w_up.grad is not None:
                    cell.w_up.grad.zero_()
                if cell.w_down.grad is not None:
                    cell.w_down.grad.zero_()
