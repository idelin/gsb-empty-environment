多尺度密集视觉预测任务在多副本分布式训练中进行跨副本空间特征归一化时，若个别分片仅含单张有效图像或空间有效区域完全被屏蔽，在线训练就会输出非数值并导致统计量持续漂移；叠加多步微批累积后，特征激活、全局统计状态及仿射参数梯度也与单机全局大批次训练产生明显偏差。请使用纯 CPU PyTorch（零第三方依赖）实现支持该多副本掩码归一化与微批累积的训练计算库，接收各分片四维特征张量、逐像素有效掩码及仿射参数，产出归一化输出、更新后的运行统计量及对应梯度。在任意副本数、非均匀有效像素比例、单样本分片、全屏蔽空分片及多步累积组合下，前向输出、运行统计量、输入梯度与仿射参数梯度相对单机全量基准误差均低于 10⁻⁵，被屏蔽像素位置的输入梯度严格为零；单副本峰值内存与本地批次体积保持线性受控（不随总副本数膨胀），并维持批级张量并行吞吐。

## 实现

`masked_norm` 只依赖 PyTorch。它按通道汇合所有副本、所有微批中的有效像素：

```
mean_c = sum(x * mask) / count_c
var_c  = sum((x - mean_c)^2 * mask) / count_c
y      = (x - mean_c) / sqrt(var_c + eps) * weight + bias
```

统计量用 `float64` 累加，方差采用中心化后的第二遍计算，避免
`E[x^2] - E[x]^2` 的消减误差。反向传播使用全局统计量的完整闭式梯度；
无效像素在统计、输出和输入梯度中都被严格清零。全空通道保持有限的
零输出，且不更新运行统计量。

## 基本用法

```python
import torch
from masked_norm import MaskedBatchNorm2d, masked_batch_norm

x = torch.randn(2, 8, 16, 16, requires_grad=True)
mask = torch.rand(2, 1, 16, 16) > 0.3

norm = MaskedBatchNorm2d(8)
y = norm(x, mask)
y.sum().backward()
```

同一进程模拟多个副本时，直接传入分区列表；不会先拼接特征张量：

```python
shards = [torch.randn(1, 8, 16, 16, requires_grad=True) for _ in range(3)]
masks = [torch.rand(1, 1, 16, 16) > 0.2 for _ in range(3)]
result = masked_batch_norm(
    shards, masks, weight=torch.ones(8), bias=torch.zeros(8), return_stats=True
)
outputs, stats = result.output, result.stats
```

真实分布式训练时，每个进程传入自己的本地微批，并提供 `process_group` 或
就地求和归约的 `all_reduce(tensor)` 回调。统计量反向所需的梯度也通过一次
打包归约完成，因此单副本内存只与本地批大小有关。

## 微批累积

直接把每个微批分别归一化再累加梯度并不等价于全量大批次。累积器会延迟到
所有本地/远端微批统计量汇总后，再统一生成输出并反向：

```python
from masked_norm import MaskedBatchNormAccumulator2d

norm = MaskedBatchNormAccumulator2d(8)
for x_mb, mask_mb in microbatches:
    norm.add(x_mb, mask_mb)
outputs = norm.finalize()          # 与全量批次一次前向的统计量一致
loss = sum(out.sum() for out in outputs)
loss.backward()
```

也可使用函数式接口 `masked_batch_norm_accumulated(microbatches, masks, ...)`。
累积器在多步之间只保留本地输入图，不保存任何远端副本张量。

## 运行统计量

训练模式下按动量更新 `running_mean` 与 `running_var`。`running_var` 使用
无偏方差；有效像素数不大于 1 的通道保留原方差，所有有效像素数为 0 的通道
完全不更新，从而避免空分片或单像素批次产生 `NaN` 和统计量漂移。
