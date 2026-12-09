# Nested RNG Checkpoint

面向单机 CPU PyTorch 的可嵌入组件，解决深层残差网络在多层嵌套激活重计算、
不均匀微批/分片、空分片、条件跳过分支和混合 Dropout/StochasticDepth 下的
随机流失步与梯度漂移问题。

## 核心不变量

- 随机掩码由 `(base_seed, step, stable_scope, operation, global_sample_id, branch, rate)`
  内容寻址，不使用微批序号、分片序号或重放次数作为随机来源。
- 每个全局样本的掩码独立生成并按全局样本 ID 拼回；同一样本在任意
  切分边界、checkpoint 原始前向和反向重放中得到完全相同的掩码。
- `ExecutionPlan` 强制分片/微批覆盖 `range(global_batch_size)` 且不重叠；
  零样本分片只记录为 `empty_shard_ids`，不产生随机 draws，也不执行反向。
- `NestedCheckpointRunner` 支持 depth `0/1/2/3+`：depth 1 逐块 checkpoint，
  更大深度在外层增加确定性二分区间 checkpoint 树。
- 所有掩码形状均显式校验；StochasticDepth 的标量 keep 被 reshape 成
  `(B,1,...)`，避免静默广播。
- 使用 `torch.autograd.graph.saved_tensors_hooks` 计量 autograd 实际保存的
  非参数张量峰值，直接对比全保留与重计算模式。

## 运行验收

```bash
python -m pip install -e .[test]
python scripts/run_acceptance.py --output acceptance-report.json
# 或
pytest -q
```

验收矩阵默认使用 `float64` 小模型以隔离浮点归约噪声，覆盖 6 种切分计划 ×
4 种嵌套深度，共 24 个组合，并额外运行全残差块强制跳过 + 空分片 + depth 3
压力场景。脚本同时测量：

- 输出与全部参数梯度的最大绝对误差，阈值 `1e-6`；
- checkpoint 相对 depth 0 的保存激活峰值下降比例，阈值 `>= 50%`；
- 前向+反向中位耗时比，阈值 `<= 1.6`。

性能配置可通过 `nested_rng_checkpoint.benchmark.PerformanceConfig` 调整
`batch_size`、`seq_len`、`d_model`、`hidden_dim` 和 `num_layers`。

## 快速嵌入

```python
import torch
from nested_rng_checkpoint import (
    NestedResidualNetwork,
    make_execution_plan,
    run_plan,
    compare_step_results,
)

torch.manual_seed(20261210)
x = torch.randn(12, 8, 16, dtype=torch.float64)
y = torch.randint(0, 5, (12,))

reference = NestedResidualNetwork(
    input_dim=16, d_model=16, hidden_dim=32, num_layers=8,
    num_classes=5, checkpoint_depth=0, rng_seed=20261210,
).to(torch.float64)
state = {k: v.detach().clone() for k, v in reference.state_dict().items()}

ref_result = run_plan(
    reference, make_execution_plan(12, (12,)), x, y, 12
)

plan = make_execution_plan(
    12,
    shard_sizes=(5, 0, 7),
    microbatch_sizes=((2, 3), (), (3, 4)),
)
model = NestedResidualNetwork(
    input_dim=16, d_model=16, hidden_dim=32, num_layers=8,
    num_classes=5, checkpoint_depth=3, rng_seed=20261210,
).to(torch.float64)
model.load_state_dict(state)

variant_result = run_plan(model, plan, x, y, 12)
report = compare_step_results(ref_result, variant_result, tolerance=1e-6)
print(report)
```

真实多进程分片可将同一个 `ExecutionPlan` 的 `sample_ids` 分发给 worker；
每个 worker 使用相同 `rng_seed` 和相同稳定 scope 调用模型。协调器不依赖进程内
可变 RNG 流的消费顺序，因此不需要在进程间复制 PyTorch 全局 RNG 状态。

## 文件结构

- `nested_rng_checkpoint/rng.py`：逻辑 RNG key、CPU stream、逐样本 Dropout/StochasticDepth。
- `nested_rng_checkpoint/checkpoint.py`：PyTorch checkpoint 封装与嵌套树。
- `nested_rng_checkpoint/model.py`：混合 Dropout、随机深度、多分支和条件跳过残差网络。
- `nested_rng_checkpoint/engine.py`：分片/微批计划、梯度累积、结果与梯度比对。
- `nested_rng_checkpoint/memory.py`：saved-tensor 峰值计量。
- `nested_rng_checkpoint/benchmark.py`：内存下降与前反向开销基准。
- `nested_rng_checkpoint/acceptance.py`：四项指标的完整验收编排。
- `tests/test_acceptance.py`：pytest 验收与单元不变量测试。

## 数值说明

RNG 一致性是严格的逻辑掩码一致性；不同批次切分下的浮点矩阵归约顺序仍可能产生
舍入差异。验收矩阵使用较小 `float64` 网络和单线程确定性 CPU 算法，使最大绝对
误差远低于 `1e-6`。生产 `float32` 模型建议保持 `torch.use_deterministic_algorithms(True)`，
并按自身维度运行 `scripts/run_acceptance.py` 校准阈值。
