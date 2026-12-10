# 跨分片 GroupNorm / Weight Standardization 对齐模块

面向纯 CPU 的 PyTorch 训练宿主：当通道维度被切分到 1–8 个张量并行单元、且
GroupNorm 组（或卷积核 fan-in）跨分片边界被劈开时，本包通过**跨分片充分统计量
归约**保证分片执行与单副本集中式参考在数值上对齐，并附带可直接运行的自动化
数值对照测试集。

## 问题根因

- 朴素分片 GroupNorm 让每个分片只对自己持有的组内通道片段计算均值/方差；
  当组边界与分片边界不重合（非整除切分）时，跨边界组的统计量只覆盖部分通道。
- 输入通道并行的 Weight Standardization 同样只在本地卷积核片段上求每输出通道
  的均值/方差，标准化后的权重与集中式不一致。
- 错误的前向统计经 autograd 反向传播到各层权重梯度，并在 15 步优化中累积放大。

## 对齐方案

1. **显式分区计划**（`shard_align/partitions.py`）：确定性的通道分片
   `shard_sizes`（均衡连续切分，支持 `C % S != 0`）与任意不等长分组
   `group_sizes`（支持非整除分组），并精确枚举每个 group 与每个 shard 的重叠段。
2. **充分统计量跨片求和**（`shard_align/groupnorm.py`、
   `shard_align/weight_standardization.py`）：每片只计算本地片段的
   `sum` 与 `sum_of_squares`（WS 按输出通道聚合 `(InC,kH,kW)`），经
   `ShardWorld` 的 sum 归约得到全局统计；计数由分区计划已知。随后各片用同一套
   全局 mean/variance（`rsqrt(var+eps)`）标准化本地通道/权重切片。
3. **激活归约**：输入通道并行卷积的部分输出经同一 sum 归约合并；复制的 bias 在
   归约后只加一次。
4. **端到端匹配宿主**（`shard_align/model.py`、`shard_align/host.py`）：
   `CentralizedAlignNet` 为单副本参考；`ShardedAlignNet` 以 S 个 `ShardUnit`
   模拟 S 个 CPU 单元，分片参数由参考参数按切片克隆（初始逻辑权重逐元素一致），
   两侧使用相同确定性数据批次与相同 Adam 超参，连续训练 15 步并逐记录误差。

单进程测试中的归约是可微的 `torch.stack(...).sum(0)`（`EmulatedShardWorld`），
autograd 会像对可微 all-reduce 一样把梯度路由回各分片参数。真实多进程部署只需把
归约接缝替换为 `torch.distributed.all_reduce`（训练图内建议
`torch.distributed.nn.functional.all_reduce`），统计张量形状与协议不变
（见 `shard_align/collectives.py`）。

## 目录结构

```
shard_align/
  partitions.py              # 分片/分组规划与跨边界重叠枚举
  collectives.py              # 跨片 sum 归约接缝 + 单进程可微模拟
  groupnorm.py                # 集中式参考 GN + 跨分片充分统计量 GN
  weight_standardization.py  # 集中式/跨分片 WS + 输入通道并行 WS 卷积
  configs.py                  # STRICT_CASES(39) 与 FULL_GRID_CASES(128)
  model.py                    # CentralizedAlignNet / ShardedAlignNet
  host.py                     # 15 步匹配训练与误差报告
  verify.py                   # python -m shard_align.verify 验收 CLI
tests/
  test_partitions.py          # 分区性质与 headline 跨边界几何
  test_kernels.py             # GN/WS 前向、WS 梯度、gradcheck、朴素错误负对照
  test_training_alignment.py  # 15 步矩阵 + 全网格单步梯度 + fp32 冒烟
  run_all.py                  # 无 pytest 时的 CLI 入口
requirements.txt
pyproject.toml
```

## 环境与运行

需要 Python >= 3.10 与 CPU 版 PyTorch（>= 2.0）：

```bash
python -m pip install -r requirements.txt
# 仅有 CPU 源时：
# python -m pip install torch --index-url https://download.pytorch.org/whl/cpu

# 自动化数值对照测试集（推荐）
python -m pytest -q

# 不依赖 pytest 的验收运行器（默认 39 个用例 x 15 步）
python -m shard_align.verify
python tests/run_all.py --quick        # 6 个代表性用例
python -m shard_align.verify --full-grid  # S=1..8 x 两种分组的 128 用例
```

## 验收契约

- 严格闸门在 **CPU `torch.float64`** 下运行（约 1e-15 量级的归约顺序舍入），
  对 `STRICT_CASES` 中每个配置断言：15 步内每一步的前向输出、6 个逻辑层参数
  （`w1/b1/gn_weight/gn_bias/w2/b2`）梯度以及损失值的最大绝对误差
  `max|a-b| <= 1e-6`，CLI 任一项越界即以非零码退出。
- 矩阵覆盖 `S=1..8` 全部路数，通道数 `C ∈ {8,10,12,15,16,24,32}`，分组包含
  整除与非整除（如 `C=10 -> (3,3,2,2)`、`C=16 -> (5,5,6)`、`C=15 -> 5 组`），
  且分片边界刻意切过组边界（如 `C=16, G=4, S=3` 的分片为 `[6,5,5]`，
  第 2、3 组均被劈开）。
- `test_exhaustive_grid_single_step_forward_and_grads` 进一步对
  `FULL_GRID_CASES`（8 个通道数 × S=1..8 × 均衡 4 组/3 组）逐配置校验
  前向与全部权重梯度 <= 1e-6。
- `test_kernels.py::test_naive_local_stats_diverge_but_aligned_does_not`
  保留了“只算分片局部矩”的错误基线作为负对照：同一跨边界配置下朴素实现误差
  `> 1e-3`，而对齐实现 `< 1e-12`，证明测试集能捕获原题故障。
- 另有 `float32` CPU 路径的结构准确性冒烟（阈值 `1e-4`）；float32 下归约顺序
  舍入本身可达 1e-5 量级，因此合同规定的百万分之一闸门以 float64 对照为准。

## 最小用法

```python
from shard_align import AlignmentCase, run_alignment

case = AlignmentCase(
    name="demo-C16-G4-S3",
    channels=16,
    group_sizes=(4, 4, 4, 4),   # 非整除于 S=3：分片 [6,5,5] 会劈开组
    num_shards=3,
    steps=15,
)
report = run_alignment(case)
print(report.max_total, report.passed(1e-6))
```

`report.max_grad_err` 给出每个逻辑层在全部 15 步中的最大梯度误差，
`reference_losses` / `sharded_losses` 给出完整损失轨迹。
