# 环形分块注意力模拟模块（Ring Attention on CPU）

面向超长上下文训练宿主的单机 CPU PyTorch 模拟实现：把输入序列沿时间维切成
长度不等的若干分片，用环形传递（`RingExchange`）逐跳调度 K/V 分片，并以
分块在线归一化（Blockwise Online Softmax）完成全局注意力，前向输出与
q/k/v 三路梯度均可参与 autograd。

## 能力覆盖

- 因果遮蔽（`causal=True`，含跨块因果边界）与双向遮蔽（`causal=False`）。
- 任意路数切分（验收覆盖 2~8 路），支持极度不均、单元素极短块、尾部整块
  全屏蔽填充（通过 `valid_key_mask` 表达）。
- 多头缩放点积（Scaled Dot-Product），缩放系数可自定义，默认 `1/sqrt(dim)`。
- 大动态范围打分：屏蔽位使用有限值 `finfo(dtype).min` 而非 `-inf`，打分先
  钳制到安全区间，任意中间张量都不会出现 `inf`/`NaN`（无非有限值泄露）。
- 内存约束：任何时刻只存在单块大小的打分矩阵，绝不拼接 `L x L` 注意力矩阵；
  测试通过 `TorchDispatchMode` 守卫和打分分配监控器双重验证。

## 目录结构

```
ring_attention/
  attention.py   # autograd Function 与 ring_attention() 入口
  kernel.py      # 单 query 分片的在线 softmax 前向/反向内核
  scores.py      # 单块打分、数值安全钳制、分配监控埋点
  masks.py       # 块级因果/填充掩码（只分配单块大小）
  ring.py        # RingExchange / KVParcel 环形调度与梯度累加器
  reference.py   # 整段稠密参考实现（仅用于数值对照）
  _monitor.py    # 打分矩阵峰值监控
tests/           # 精度、内存、调度、校验四类测试
benchmarks/      # L=4000 耗时与峰值内存基准
examples/        # 最小示例
```

## 快速开始

```python
import torch
from ring_attention import ring_attention, dense_reference_attention

B, H, L, D = 2, 4, 24, 16
q = torch.randn(B, H, L, D, dtype=torch.float64, requires_grad=True)
k = torch.randn_like(q, requires_grad=True)
v = torch.randn_like(q, requires_grad=True)

split_lengths = [1, 3, 8, 12]                 # 非均匀、含单元素块
valid_key_mask = torch.ones(B, L, dtype=torch.bool)
valid_key_mask[:, -4:] = False                # 尾部整块全屏蔽

out = ring_attention(
    q, k, v, split_lengths,
    causal=True,
    valid_key_mask=valid_key_mask,
)
out.sum().backward()                          # 得到 q/k/v 三路梯度

ref = dense_reference_attention(
    q, k, v, causal=True, valid_key_mask=valid_key_mask
)
```

也可直接运行示例：`python examples/quickstart.py`。

## 数值约定（与参考实现严格一致）

- 屏蔽位用有限的极小值，softmax 前按行减去运行最大值，全程无 `-inf` 参与运算。
- 整行全屏蔽的 query（例如因果位置 0 之外的填充行）输出显式置零，其梯度也为零。
- 环形内核采用 FlashAttention 风格运行统计量：维护每行 `running_max` 与
  `running_sum`，每来一个 K/V 分片就重缩放历史累加器并合并当前块。
- 反向使用前向保存的 log-sum-exp 重算块概率，配合
  `D_i = rowsum(dO * O)` 计算标准 softmax 雅可比梯度。

## 运行测试

```bash
python run_tests.py                 # 或 python -m unittest discover -s tests -v
python -m benchmarks.bench_4000     # L=4000 前向+反向耗时/内存对照
```

### 精度与 dtype

- 验收阈值（前向输出与 dq/dk/dv 的绝对误差、显著值位置相对误差）：
  `float64` 为 `1e-5`；`float32` 受单精度舍入限制，测试使用 `2e-3` 的工程余量。
  需要严格满足 `1e-5` 的宿主场景请使用 `torch.float64` 输入。
- 误差判定同时采用 numpy 风格组合容差 `|a-b| <= tol + tol*|b|`，覆盖近零值。
- 所有测试都断言输出与梯度中不存在非有限值。

### 内存验收原理

- `tests/test_memory.py` 中的 `NoFullSequenceMatrixGuard` 拦截环形计算期间的
  每个算子输出，一旦出现末两维都达到完整序列长度 `L` 的四维注意力张量立即失败。
- `ScoreAllocationMonitor` 记录内核真实分配的打分矩阵，断言峰值 numel 不超过
  `B * H * max_block * max_block`，即严格受最大单块尺寸约束。

### 四千长度基准

`benchmarks/bench_4000.py` 默认 `L=4000, ways=8, dtype=float32, B=1, H=2, D=32`，
打印环形与稠密实现的前向+反向最佳耗时、耗时比、打分峰值 numel/形状、有限值
检查与最大绝对误差。可用环境变量调整，例如：

```bash
BENCH_DTYPE=float64 BENCH_WAYS=4 python -m benchmarks.bench_4000
```

## 设计说明

- 单机模拟以一个环形缓冲区表达真实 rank 间的逐跳传递：第 `step` 跳 rank `i`
  看到初始属于 rank `(i-step) mod P` 的 K/V 分片；反向阶段同一条环复用，
  每个 K/V 分片自带 dK/dV 累加器随环流动，整轮后回到归属 rank。
- 模块只依赖 PyTorch（基准/测试额外用 numpy 风格误差判定，numpy 为可选）。
