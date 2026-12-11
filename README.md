语音识别多副本并行计算 CTC 时序连接分类损失时，一旦某些分片出现目标序列长于输入帧数、整分片无有效样本或各分片有效样本数悬殊，归约后的全局标量损失与对数概率梯度便与单机参考剧烈偏离，无效路径甚至向整批梯度扩散非有限值。请编写零第三方依赖的 CPU PyTorch 可导入分布式时序连接分类损失模块。须在任意分片数、极度不均匀样本分配、空有效分片、重复相邻标签及目标超长屏蔽场景下，全局损失与发射概率梯度相对单机全量基准误差不超过 10⁻⁵，无效样本梯度恒为零；禁止把全量发射矩阵汇总到单副本统一求解，内存与计算开销按有效帧数受控且不退化为逐条循环。

## 实现

主模块为 `distributed_ctc.py`，仅依赖 PyTorch 与 Python 标准库；`ctc_distributed.py`、`distributed_ctc_loss.py`、`solution.py` 是同一实现的兼容导入入口。

核心性质：

- 每个分片/副本独立执行批量化 log 域 CTC 前向与反向，时间维顺序递推、批次与展开状态维并行，不按样本写 Python 循环。
- 支持 `(T, B, C)` 与 `batch_first=True` 的 `(B, T, C)` 发射对数概率，支持一维拼接目标和二维 padding 目标。
- 对目标超长、重复相邻标签缺少 blank 分隔、空目标、零帧等不可对齐样本返回零损失且反向梯度严格为零。
- 分片归约只拼接形状为 `(B,)` 的标量损失和计数，不 `cat`/`all_gather` 发射矩阵。
- 默认 `reduction="mean"` 的分母是全局样本数（包含被屏蔽的无效样本），与 `F.ctc_loss(..., zero_infinity=True)` 的单机全量口径一致；需要按有效样本归一化时传 `normalize_over_valid=True`。
- `DistributedCTCLoss` 配合 `torch.distributed`（CPU 推荐 Gloo）使用全局计数 all-reduce 和可微分标量 all-reduce；不均分片按实际样本数加权，而不是按副本数平均。

进程内任意分片模拟：

```python
import torch.nn.functional as F
from distributed_ctc import sharded_ctc_loss

log_probs = F.log_softmax(logits, dim=-1).detach().requires_grad_(True)
loss = sharded_ctc_loss(
    log_probs,
    targets_flat,
    input_lengths,
    target_lengths,
    shard_sizes=[0, 3, 0, 17, 5],
    reduction="mean",
)
loss.backward()
```

真实多副本：

```python
from distributed_ctc import DistributedCTCLoss

loss_fn = DistributedCTCLoss(blank=0, reduction="mean")
loss = loss_fn(local_log_probs, local_targets, local_input_lengths, local_target_lengths)
loss.backward()
```

验证：

```bash
python -m pytest tests/test_distributed_ctc.py -q
```

`tests/test_distributed_ctc.py` 覆盖与 `torch.nn.functional.ctc_loss` 的数值对齐、重复标签/超长场景、零有效分片、零样本分片、极端 `shard_sizes`、`batch_first` 和无效样本梯度恒零。
