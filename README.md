# sharded_adamw

纯 CPU PyTorch 的分片 AdamW 组件，零额外运行时依赖。支持：

- 1–8 路及任意分片数，参数与优化器状态按 shard 本地保存；
- 解耦权重衰减、全局梯度范数裁剪、动态损失缩放；
- 全局非有限梯度判定：任一分片出现 inf/nan 时所有分片一致跳过；
- 冻结参数、全冻结空分片、每参数独立的 step 计数；
- 微批累积、不同微批切分、切换分片数后状态重分片；
- `torch._foreach_*` 批更新，避免逐参数 Python 计算循环。

分片之间只通信一个小型标量向量：

```
[found_inf, local_squared_norm]
```

不会汇集完整参数或梯度。参数/矩状态/步数始终留在所属 shard。

## 快速使用

### 单进程内模拟多分片（推荐用于测试与 CPU 训练）

```python
import torch
from sharded_adamw import GradScaler, ShardedAdamW

model = torch.nn.Sequential(
    torch.nn.Linear(64, 128),
    torch.nn.Tanh(),
    torch.nn.Linear(128, 10),
)

optimizer = ShardedAdamW(
    model.parameters(),
    lr=1e-3,
    betas=(0.9, 0.999),
    eps=1e-8,
    weight_decay=1e-2,
    max_grad_norm=1.0,
    num_shards=4,
    shard_strategy="balanced",   # 或 "round_robin"
)
scaler = GradScaler(init_scale=2**16, growth_interval=2000)

for inputs, targets in loader:
    optimizer.zero_grad(set_to_none=True)
    micro_batches = list(zip(inputs.chunk(4), targets.chunk(4)))
    for micro_inputs, micro_targets in micro_batches:
        loss = criterion(model(micro_inputs), micro_targets) / len(micro_batches)
        scaler.scale(loss).backward()
    scaler.step(optimizer)   # 先 unscale，再全局裁剪/跳过并更新
    scaler.update()
```

`ShardedAdamW` 不传 `shard_index` 时，一个对象内部按 lock-step 驱动所有
分片。每条参数只由 owner 分片更新，状态只创建一次。

### 真正的多进程 rank-local 模式

```python
import torch.distributed as dist
from sharded_adamw import ShardedAdamW, TorchDistributedCollective

dist.init_process_group("gloo")
collective = TorchDistributedCollective()

optimizer = ShardedAdamW(
    model.parameters(),   # 每个 rank 使用相同顺序的完整参数列表
    lr=1e-3,
    weight_decay=1e-2,
    max_grad_norm=1.0,
    num_shards=collective.world_size,
    shard_index=collective.rank,
    collective=collective,
    sync_parameters=True,  # ZeRO 风格：更新后广播 owner 参数
)

# 每个 rank 必须一起调用；全局 norm 与非有限标记通过标量 all-reduce 得到。
optimizer.step()
```

`sync_parameters=True` 使用逐参数 broadcast，而不是 all-gather。若模型本身
已经按 rank 切分，不需要同步参数时保持默认 `False`。

## 更新语义

每个实际执行的 step 对满足 `requires_grad=True and grad is not None` 的参数：

1. 先除以当前 loss scale；
2. 全局检查非有限值。任一分片非有限时，所有分片都不改参数、不改矩、不增
   step 计数；
3. 用 float64 累积分片平方和，只 all-reduce 标量，得到全局梯度范数；
4. 应用全局裁剪系数；
5. 解耦权重衰减；
6. 更新一阶/二阶矩与对应参数的 step；
7. 按偏差修正执行 AdamW 参数更新。

冻结参数（`requires_grad=False`）和本步没有梯度的参数不分配状态、不递增
step。不同参数可以有不同 step，仍与单机逐参数语义一致。

微批累积不需要额外模式：把每个 micro-batch 的 loss 除以 micro-batch 数后
反传，再调用一次 `step()` 即可，等价于单个大 batch 的梯度。

## 状态重分片

`state_dict()` 以全局参数序号的稳定键保存状态，因此可以从 1 个 shard 保存，
加载到 3/5/8 个 shard 继续训练：

```python
checkpoint = optimizer.state_dict()

new_optimizer = ShardedAdamW(
    model.parameters(), lr=1e-3, num_shards=7, max_grad_norm=1.0
)
new_optimizer.load_state_dict(checkpoint)
```

rank-local 模式下，每个 rank 只加载自己拥有的状态，不会因加载而复制其他
分片的矩状态。

单进程模拟模式还可以直接切换并行度而不重建对象：

```python
optimizer.reshard(7, shard_strategy="balanced")
```

状态按参数而非 shard 保存，因此重分片不会触发全量参数/梯度汇集。

## 内存与吞吐

- `exp_avg`、`exp_avg_sq` 与 step 只对 owner 分片的活跃参数创建。
- `shard_strategy="balanced"` 按元素数贪心均衡；参数大小相近时，单分片状态
  峰值约为总量的 `1 / num_shards`。
- `optimizer.shard_state_nbytes()` / `max_shard_state_nbytes()` 返回每个分片
  及单分片峰值的状态字节数，便于验收。
- 参数更新按 `(dtype, param_group)` 分桶后用 `torch._foreach_*` 批量执行，
  比逐参数 Python 循环显著减少调度开销；不支持 foreach 的 dtype 会自动回退。

## 与单机参考的一致性

测试使用的参考实现是逐参数标量 AdamW。验收覆盖：

- `num_shards = 1..8`，有/无裁剪、冻结参数、空分片；
- 某分片偶发 nan/inf 时，参数、矩、step 全部不变且全局跳过判定一致；
- 动态 loss scale 的 backoff/growth 轨迹与跳过判定；
- 微批切分为 1/2/5/8/16/32 份；
- 1 个 shard 的 checkpoint 重分片到 7 个 shard；
- 线程化 rank-local collective；
- 分片状态内存随 shard 数下降；
- foreach 批更新吞吐优于逐参数循环。

运行：

```bash
python -m pytest -q
```

测试容差为绝对误差和相对误差均不超过 `1e-6`（浮点常数比较使用
`atol + rtol * |reference|`）。

## API

- `ShardedAdamW(params, ..., num_shards=N, shard_index=None, collective=None)`：
  分片 AdamW。
- rank-local 模式若传入的 `params` 已经只是本 rank 的参数子集，设置
  `local_params_only=True`；此时不要同时启用 `sync_parameters`。
- `GradScaler(...) / DynamicLossScaler(...)`：动态损失缩放。
- `assign_parameter_shards(params, num_shards, strategy)`：确定性参数分片。
- `NullCollective`、`LocalCollective`、`TorchDistributedCollective`、
  `make_collective(...)`：collective 适配器。

所有实现仅依赖 PyTorch 本身。
