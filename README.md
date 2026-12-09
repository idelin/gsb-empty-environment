扩散生成模型训练流水线在多路分片与多微批梯度累积（GradAccumulation）之上叠加了自适应预热衰减的影子权重指数移动平均（ShadowEMA / DecayWarmup）机制，用于稳定长周期采样质量。但在引入实时数据质检跳过损坏微批（BadBatchSkip）以及故障容灾断点续训后，团队发现恢复出来的影子权重验证指标明显落后于单副本连续训练基线：排查线索显示，部分被跳过的坏微批错误推进了衰减步数，乱序到达的微批累积权重在分片间归一化口径不一，且中途落盘后重启加载时影子衰减率预热曲线与主优化器步数计数器（OptimizerStepClock）发生错位。请为生成模型训练宿主实现可导入的梯度累积与影子权重协同调度组件，在单机 CPU 的 PyTorch 环境下处理可变微批累积步数、坏微批过滤跳过、样本有效权重归一、乱序微批重组与全量状态持久化恢复。验收要求同时达成：在穿插坏微批跳过、整轮累积窗口全为坏批的空步、乱序微批到达以及多次中断保存重加载的连续训练中，主模型参数与影子模型参数在每个有效优化步后与单副本连续参考实现的最大绝对误差不超过 1e-6；衰减率严格保持预期单调演化，空步不得污染影子权重或错移步数计数器；状态快照序列化与恢复耗时及额外内存开销均控制在规定预算之内。

---

## 交付实现：`shadow_gsb`

上述需求由可导入的纯 PyTorch（CPU）包 `shadow_gsb` 实现，并附带完整 pytest 验收套件与独立验收脚本。任务 id 别名包 `w10_a84d9776af` 重新导出同一套公开 API。

### 模块结构

- `shadow_gsb/clock.py`：`OptimizerStepClock`（唯一的有效优化步计数器）与 `DecayWarmup` / `DecayWarmupConfig`（linear / exponential / rational / classic / constant 五种单调预热曲线，曲线是时钟步数的纯函数，自身不持有计数器）。
- `shadow_gsb/records.py`：`MicroBatch`（seq / window_id / slot / shard_id / sample_weight / gradients / valid）、`BadBatchSkip`（质检门控与跳过台账，坏批只生成槽位墓碑）、`ReorderBuffer`（按 `(window_id, slot)` 重组、按游标连续地按规范窗口序发射、去重、可变窗口、状态序列化）。
- `shadow_gsb/aggregate.py`：`aggregate_window_gradients` 做**窗口级、跨全部分片**的有效权重归一 `Σ wᵢgᵢ / Σ wᵢ`（支持 `sample_weighted` / `microbatch_equal` / `raw_sum`），以及 `bind_gradients_to_model`、`harvest_gradients`。
- `shadow_gsb/ema.py`：`ShadowEMA`，每个有效优化步恰好更新一次 `s ← d·s + (1-d)·p`，衰减率取自时钟当前步。
- `shadow_gsb/engine.py`：`execute_window` 是协调路径与单副本参考路径**共享**的唯一窗口执行序列（聚合 → 绑定 → optimizer.step → clock.advance → EMA）。
- `shadow_gsb/coordinator.py`：`GradAccumShadowCoordinator`（别名 `GradAccumulationScheduler` / `ShadowGradAccumCoordinator`）门面，串联上述全部机制与 `state_dict` / `save_checkpoint` / `load_checkpoint` / `resume`。
- `shadow_gsb/checkpoint.py`：版本化、原子写（tmp + `os.replace`）的 `torch.save` 全量快照与预算检查。
- `shadow_gsb/reference.py`：`SingleCopyContinuousReference` 单副本连续基线。
- `shadow_gsb/acceptance.py`：复现全部故障模式的端到端验收场景（24 窗口、两个全坏空窗、4 分片 seeded 乱序、3 次保存/重启/加载、SGD-momentum 与 Adam），逐有效步比对主/影参数 ≤ `1e-6` 并校验衰减单调与对齐。
- `tests/`：时钟/曲线、乱序重组、跨分片归一回归、EMA、全量检查点往返与预算、真实 `backward` 端到端、以及 headline 1e-6 等价性测试。

### 关键正确性约定

- **坏批/空窗零副作用**：`valid=False` 的微批只占用窗口槽位；窗口内无有效微批（或有效权重和为 0）时返回 `empty_window`，不调用 optimizer、不推进 `OptimizerStepClock.step`、不更新 EMA、不改变衰减率；空窗只累加到独立的 `empty_windows` 统计。
- **归一化口径唯一**：分母是整个窗口跨所有分片的有效样本权重之和；绝不在分片内各自归一后再平均（`tests/test_aggregation.py::test_global_shard_normalization_differs_from_buggy_per_shard` 固化了该回归）。
- **顺序确定性**：乱序到达只进入重组缓冲；窗口仅在全部槽位有处置后按窗口 id 游标连续发射，窗口内按 slot/seq 规范序求和。协调路径与参考路径调用同一聚合/执行函数、同一操作顺序；开发期的 float64 等价镜像（`tools/mirror_verify.mjs`）在完整乱序 + 3 次保存恢复场景下实测主/影参数最大误差为 `0`，torch 验收以 `1e-6` 为硬阈值。
- **恢复不错位**：快照包含 config、clock、schedule config、EMA 影子张量、optimizer state、model state、QC 台账与**在途重组缓冲**；重启后时钟恢复到精确步数，衰减曲线由 config + clock 纯函数重建，预热曲线与 `OptimizerStepClock` 天然对齐。
- **预算可控**：常驻额外张量仅为一份影子模型（`P`）加有界的在途窗口贡献（≤ 待闭合槽位 × `P`）；快照体积与耗时由 `check_budget` 按 `参数字节数 × 24 + 4MiB`、保存/加载各 10s 的宽松上限校验，`Coordinator.memory_report()` 给出确定性字节账。

### 使用方式

```python
import torch
import torch.nn as nn
from shadow_gsb import CoordinatorConfig, GradAccumShadowCoordinator, MicroBatch

model = nn.Sequential(nn.Linear(12, 24), nn.Tanh(), nn.Linear(24, 4))
optimizer = torch.optim.SGD(model.parameters(), lr=0.05, momentum=0.9)
config = CoordinatorConfig(window_size=6, ema_warmup_steps=8, ema_decay_max=0.99)
coord = GradAccumShadowCoordinator(model, optimizer, config)

for batch in shuffled_arrival:          # MicroBatch(seq=..., window_id=..., slot=...,
    outcomes = coord.submit(batch)       #   shard_id=..., gradients={name: tensor},
    for out in outcomes:                 #   sample_weight=..., valid=...)
        print(out.kind, out.step, out.decay)

coord.save_checkpoint("checkpoints/run.pt")
restarted = GradAccumShadowCoordinator.resume(
    "checkpoints/run.pt", model, optimizer, config
)
```

质检跳过可直接构造墓碑或使用 `coord.report_bad(seq=..., reason="nan_loss")`；真实 autograd 梯度可用 `shadow_gsb.aggregate.harvest_gradients(model)` 在 `loss.backward()` 后按参数名克隆。

### 运行验收

```bash
pip install -e .[test]        # 或确保环境中已有 torch>=2.0 与 pytest
python run_acceptance.py       # 端到端 1e-6 / 单调衰减 / 空步 / 多次恢复 / 预算报告
pytest -q                      # 完整测试套件
```

`python -m shadow_gsb.acceptance` 等价于 `python run_acceptance.py`；设置 `SHADOW_GSB_REPORT_JSON=report.json` 可落盘结构化报告。无 PyTorch 的环境下，`node tools/mirror_verify.mjs` 提供同一状态机与场景的 float64 镜像验证（用于开发期算法核对，非权威验收）。
