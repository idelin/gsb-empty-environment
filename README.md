# asl-dist: 分布式多标签非对称重加权损失与频次统计

仅依赖 CPU PyTorch 的可导入模块，解决极端长尾多标签分类在多副本并行下的
ASL 损失、动量类别正负频次表与对数几率梯度相对单机基准的漂移问题。

## 设计要点

- **全局损失精确归一化**：每个副本只在本地 `(N, C)` 批次上计算逐条目损失，
  随后对"损失分子标量 + 有效条目计数标量"做一次 `all_reduce(SUM)`，
  `loss = 全局损失和 / 全局有效条目数`。归一化分母是 detach 的全局常量，
  因此各副本对本地 logits 的梯度与单机全量目标严格一致（仅差浮点归约顺序，
  远低于 1e-6）。标量归约在 float64 中进行。
- **全负 / 全屏蔽 / 零行分片安全**：这些分片贡献零分子、零分母与零梯度，
  不会使归一化失衡；全局计数为 0 时损失定义为可反传的 0。
- **跨步频次统计**：`ClassFrequencyTracker` 以 EMA 维护每类正/负条目计数
  （float64）。微批在前向中累加进 pending 缓冲区，`commit_step()` 每步
  恰好执行一次"all-reduce 计数 + 动量更新 + 清零 pending"，所有副本状态
  逐位一致，不会随微批累积重复计数。
- **聚焦/类别重加权一致**：类别重加权（逆 sqrt 频率、均值归一）只依赖已
  同步的 EMA 状态，各副本算出的权重完全相同，归一化不受分片失衡影响。
- **通信与内存有界**：通信量仅为标量与 `(C,)` 向量；绝不把标签/预测张量
  收集到单点重算；峰值内存为 O(本地批次 × 类别数)，前向为纯张量批计算。

## 用法

```python
import torch.distributed as dist
from asl_dist import AsymmetricMultiLabelLoss

dist.init_process_group("gloo", ...)
loss_fn = AsymmetricMultiLabelLoss(num_classes=C, gamma_pos=1.0,
                                   gamma_neg=4.0, clip=0.05, momentum=0.9)

for step in range(steps):
    for micro in range(accum):                 # 微批累积
        logits = model(x_local)                # 本地 (N, C)
        loss = loss_fn(logits, y_local, mask_local) / accum
        loss.backward()
    loss_fn.commit_step()                      # 每步一次：同步并更新频次 EMA
    optimizer.step(); optimizer.zero_grad()
```

`mask` 为布尔 `(N, C)`，`False` 表示标签缺失；可省略。无进程组时模块
自动退化为单机语义，可直接作为单机基准使用。

## 验证

- `python tests/test_distributed_parity.py`：gloo/CPU 下对 world size
  1/2/3/5，比较多步微批累积的全局损失、正负频次状态与 logits 梯度，
  容差 1e-6（覆盖全负分片、全屏蔽分片、零行分片、极端长尾）。
- `node validation/mirror_check.js`：归约/归一化/EMA 算法的纯数值镜像
  校验（无需 Python 环境）。

## 问题背景（原始需求）

极端长尾多标签分类在多副本并行计算 ASL 非对称概率裁剪重加权损失并动态维护跨步类别正负频次统计时，由于稀有类别在多数分片呈全负样本或带有标签缺失掩码，各副本局部频次汇总与聚焦权重归一化容易失衡，导致全局损失、动量频次表及对数几率梯度持续偏离单机基准。本模块要求在任意分片数、极端长尾正样本分布、全负样本分片、全屏蔽空分片及多步微批累积下，连续多步的全局损失、类别正负频次状态及对数几率梯度相对单机基准误差均不超过 10⁻⁶；严禁收集全量标签与预测张量到单点重算，峰值内存随本地批次与类别数受控并保持纯张量批吞吐。
