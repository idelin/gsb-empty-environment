"""单机 CPU 环形分块注意力（Ring Attention）模拟模块。

公开接口
--------
ring_attention(q, k, v, split_lengths, causal=False, scale=None,
               valid_key_mask=None)
    与 ``torch.nn.functional.scaled_dot_product_attention`` 语义对齐的环形分块
    实现，输入/输出形状均为 ``[batch, heads, seq, dim]``，可直接参与 autograd。

dense_reference_attention(q, k, v, ...)
    整段未切分的稠密参考实现，用于数值对照。

RingExchange
    显式的环形分片推进模拟器（K/V 分片与梯度累加器随环流动）。
"""

from .attention import RingAttentionFunction, ring_attention
from .reference import dense_reference_attention
from .ring import RingExchange, KVParcel
from .kernel import online_softmax_forward, online_softmax_backward
from .scores import materialize_block_score
from ._monitor import ScoreAllocationMonitor, attach_monitor
from . import _monitor

__all__ = [
    "ring_attention",
    "RingAttentionFunction",
    "dense_reference_attention",
    "RingExchange",
    "KVParcel",
    "online_softmax_forward",
    "online_softmax_backward",
    "materialize_block_score",
    "ScoreAllocationMonitor",
    "attach_monitor",
    "_monitor",
]
