SequenceParallel 训练引擎把极长特征或隐层维度拆分到多个分块逐段计算 StreamingNorm 归一化后，一旦输入呈现大偏移量叠加微小方差波动或尾段接近 Underflow 数值下溢，简单的分段矩合并会丢失有效尾数，致使输出特征及反向传播中均方根缩放项的梯度明显漂移。请为该引擎开发可导入的 Python 分块流式归一化模块（基于 CPU 版 PyTorch，覆盖 LayerNorm 与 RMSNorm 两种主流语义及可学习仿射变换）。要求任意不均匀 ShardedDim 分块划分子区间下，前向输出、输入梯度与参数梯度均与整张量高精度基线在百万分之一容差内对齐，并通过 Jacobian 数值梯度检验；计算过程按单分块内存受限，不拼回完整张量；稳定处理零方差常数特征、极端量级跨度及单元素尾部切片。

## 分块流式归一化

`streaming_norm` 提供 `streaming_layer_norm` / `streaming_rms_norm`
函数，以及可学习的 `StreamingLayerNorm` / `StreamingRMSNorm` 模块。
归一化维可以是任意维；`ShardedDim` 支持不均匀分块长度、边界或半开区间。

```python
import torch
from streaming_norm import ShardedDim, StreamingLayerNorm

x = torch.randn(8, 4096)
norm = StreamingLayerNorm(
    4096,
    shard_sizes=ShardedDim.from_sizes(4096, [257, 1023, 1, 2815]),
)
y = norm(x)
y.sum().backward()
```

数值实现要点：

- 所有矩统计在 `float64` 中累加，但每次只把一个分块转换成双精度；
- 先以首元素为锚点做补偿（Neumaier）一阶矩，再以该均值为锚点做第二遍中心二阶矩，避免大偏移量下 `E[x^2] - E[x]^2` 的灾难性消去；
- RMSNorm 的均方由 `mean^2 + variance` 重建，并用 `hypot` 与分段缩放避免极端量级下的上溢/下溢；
- 反向传播同样逐块重算 `xhat`，用分块补偿归约得到输入梯度所需的两个标量矩，不拼接完整中间张量；
- 常数特征、零方差、单元素尾块以及接近 underflow 的尾段均由同一套双精度路径处理。

运行验证：

```bash
python -m pytest tests/test_streaming_norm.py
```
