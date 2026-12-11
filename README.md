# CPU BF16 分布式混合精度步进组件

`mpdist` 只依赖 CPU PyTorch。模型参数保留 BF16 工作副本，优化器更新独立的
FP32 主权重；梯度逐微批转换并累积到 FP32，随后在 gloo 上做一次 all-reduce。
不使用全量微批汇总、单点重算或 CUDA。

## 快速使用

```python
import torch
import torch.distributed as dist
from mpdist import DistributedMixedPrecisionStepper

dist.init_process_group("gloo")  # 单进程时可不初始化

model = torch.nn.Linear(16, 4).cpu()
optimizer = torch.optim.SGD(model.parameters(), lr=1e-3)
stepper = DistributedMixedPrecisionStepper(
    model,
    optimizer,
    accumulation_steps=4,
    initial_scale=2.0**16,
    growth_factor=2.0,
    backoff_factor=0.5,
    growth_interval=20,
)

for global_step in range(100):
    for micro_step in range(stepper.accumulation_steps):
        x, y = next_batch_for_this_rank_and_micro_step()
        loss = torch.nn.functional.mse_loss(model(x), y)
        stepper.backward(loss)
    applied = stepper.step()
```

同一逻辑批次被切成 `world_size * accumulation_steps` 个等大小微批时，
更新量是全部微批梯度的算术平均。`step()` 先同步各副本的溢出标志：
任一副本出现 inf/nan 时所有副本一起跳过，并且只回退一次缩放因子。
成功步达到 `growth_interval` 后所有副本一起增长缩放因子。

## 关键性质

- BF16 前向/反传：模型参数和 autograd 梯度保持 `torch.bfloat16`。
- FP32 主权重：每步只更新 FP32 master，然后把结果舍入回 BF16 工作副本。
- 精确平均：每个微批梯度先转 FP32 并无损地除以 2 的幂缩放因子，再按
  `world_size * accumulation_steps` 的实际微批总数归一化。
- 全局一致跳过：溢出标志用单次 int64 all-reduce 同时同步标志和微批计数；
  不会发生某个副本更新而另一个副本回退的分叉。
- 内存：常驻权重状态为 BF16 工作副本 + FP32 master，即每元素 6 字节，
  小于两份 FP32 权重副本的 8 字节；梯度使用 master 自带的单个 FP32
  gradient buffer，并在步进后立即释放。
- 吞吐：梯度 all-reduce 按参数进行，不做全模型拼接或微批收集；BF16
  autograd 梯度在 post-accumulate hook 中立即消费，避免额外长期副本。

## 主要接口

- `DistributedMixedPrecisionStepper(model, optimizer=None,
  master_parameters=None, accumulation_steps=1, ...)`：主组件。
- `stepper.backward(loss)`：按当前 scale 缩放 loss，执行反传并累积 FP32 梯度。
- `stepper.step() -> bool`：全局同步溢出、all-reduce、更新 master 和 BF16 副本；
  `True` 表示更新成功，`False` 表示全局跳过。
- `stepper.zero_grad()`、`stepper.set_accumulation_steps(n)`、
  `stepper.refresh_low_precision_weights()`、`state_dict()` / `load_state_dict()`。
- `stepper.master_parameters` / `stepper.low_precision_parameters`：分别访问
  FP32 master 和 BF16 工作副本。
- `SynchronizedGradScaler`：需要自己管理优化器时使用的全局同步缩放器。
- `DistributedGradientAccumulator`：已有自定义反传、只需要一致梯度归约和溢出
  语义时使用的低层组件。

兼容导入面包括 `mixed_precision_distributed`、`mixed_precision_step`、
`distributed_amp`、`bf16_distributed` 和 `solution`。

## 参考等价语义

设有 `R` 个副本、每副本 `A` 个等大小微批，微批 `i` 的损失均值为 `L_i`，
当前缩放因子为 `S`。组件计算

```text
g = (1 / (R*A)) * sum_i float(backward(L_i * S)) / S
```

若任一 `backward` 产生非有限梯度，则本次 `g` 被丢弃，主权重、BF16 副本和
优化器状态均不变，`S <- max(min_scale, S * backoff_factor)`。否则用 `g`
执行优化器更新，再令 `bf16_weight <- round_to_bf16(fp32_master)`。这一语义
与服务端把同样 `R*A` 个微批顺序处理后的全局参考一致，与副本/累积划分无关。
