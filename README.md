# 分布式 MoCo 动量队列对比模块

零外部运行依赖，仅需 CPU 版 PyTorch（`torch>=1.12` 即可，代码不依赖 GPU 或第三方包）。

## 核心保证

- 队列是固定容量环形缓冲区，永久内存严格为 `capacity * feature_dim`，不会保存历史批次。
- 每次全局步只做一次批量环形写入；单步入队量超过容量时只保留全局尾部 `capacity` 条。
- 多副本按 rank 顺序拼接当前微批，因此副本数、变长微批和空微批不会改变全局更新次序。
- 队列指针按全局入队总数取模，超容量时仍与逐条环形写入的最终状态完全一致。
- 动量编码器每个全局优化步只做一次 EMA，不按样本数或副本数重复更新。
- 损失支持按全局样本数正确归一，避免不同微批大小下的梯度偏差。

## 快速使用

```python
import torch
from torch import nn
from distributed_moco import DistributedMoCo

encoder = nn.Sequential(nn.Linear(128, 256), nn.ReLU(), nn.Linear(256, 64))
model = DistributedMoCo(
    encoder,
    capacity=4096,
    feature_dim=64,
    momentum=0.999,
    temperature=0.07,
    world_size=1,
)

q = model.encode_online(images_q)
k = model.encode_momentum(images_k)
loss = model.contrastive_loss(q, k)
loss.backward()

optimizer.step()
model.after_optimizer_step(k.detach())  # 一次全局 EMA + 一次全局入队
```

只使用队列时：

```python
from distributed_moco import MomentumQueue

queue = MomentumQueue(capacity=1024, dim=64, dtype=torch.float32)
queue.enqueue(features.detach())          # [N, 64]，N 可以大于 1024
queue.dequeue_and_enqueue(next_features)  # MoCo 兼容别名
queue.queue                               # [1024, 64] 固定矩阵
queue.ptr                                 # 下一个写位置
queue.count                               # 有效条数，最多 capacity
```

## 分布式模式

### PyTorch 进程组（推荐）

```python
import torch.distributed as dist

model = DistributedMoCo(
    encoder,
    capacity=4096,
    feature_dim=64,
    process_group=None,   # 默认进程组
)
```

初始化 `torch.distributed` 后，队列会先交换各 rank 的微批长度，再只收集全局尾部所需的特征，避免为超容量批量物化不可保留的前缀。所有 rank 必须对每个全局步调用同一集合操作。

### 单进程模拟多副本

```python
from distributed_moco import make_replica_queues

group, queues = make_replica_queues(
    world_size=4,
    capacity=1024,
    dim=64,
    dtype=torch.float32,
)

for rank, local_batch in enumerate(local_batches):
    queues[rank].enqueue(local_batch)  # rank 顺序决定全局顺序

# 最后一次调用完成后，四个副本的 queue / ptr 完全一致
```

也可以不给 `replica_group`，只传 `world_size` 和 `rank`，模块会为同一配置自动建立进程内组。显式 `make_replica_queues` 更适合互不干扰的测试场景。

## 损失归约语义

`distributed_info_nce_loss(..., reduction="mean")` 是默认值，对应 DDP 的梯度平均：

```text
local_loss = world_size * sum(local anchor losses) / global_batch_size
```

如果各副本手动求和梯度，请使用 `reduction="sum"`：

```text
local_loss = sum(local anchor losses) / global_batch_size
```

两种模式在副本梯度分别“平均”或“求和”后，都严格等于单机全局批次的平均 InfoNCE 梯度。`reduction="local_mean"` 仅用于诊断；它在微批大小不等时不具备全局等价性。

## 高层训练

```python
loss = model.train_step(
    images_q,
    images_k,
    optimizer,
    sync=True,
    average_gradients=True,  # 与 default reduction="mean" 匹配
)
```

`train_step` 的顺序固定为：前向、反向、梯度归约、优化器更新、一次 EMA、一次全局入队。空的本地微批会产生零梯度，不会跳过队列全局步或改变指针。

单进程模拟时，前 `world_size - 1` 次 `train_step` 会暂存本次 `q/k`；最后一个 rank 到达后统一拼全局 key、计算并反向、归约梯度、更新参数、执行一次 EMA 和一次队列写入。因此请在整组调用结束后再比较各副本状态；前几个 rank 当次返回的 loss 是占位标量，最后一个 rank 返回真实 loss。直接调用 `forward` / `contrastive_loss` 时则需显式传入 `all_rank_keys` 或 `keys_global`。

## 兼容入口

以下导入均可用：

```python
from distributed_moco import DistributedMomentumQueue, MoCoQueue, MomentumQueue
from moco_queue import MomentumQueue
from momentum_queue import MomentumQueue
from moco import DistributedMoCo, distributed_info_nce_loss
```

主要别名：`DistributedMoCo` / `MoCo`、`DistributedMomentumQueue` / `MoCoQueue` / `MomentumQueue`、`update_momentum_encoder` / `ema_update` / `momentum_update`。

EMA 默认只更新动量编码器的可学习参数（与经典 MoCo 一致）；如需同时滑动更新 BatchNorm 等浮点 buffer，可传 `ema_buffers=True`。

## 测试

```bash
python -m unittest discover -s tests -v
```

测试覆盖任意副本数下的变长微批、空微批、超容量入队、连续多轮队列/指针/EMA 状态，以及在线分支相对单机全局步的梯度误差（`rtol=atol=1e-6`）。
