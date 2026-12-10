# Cross-Shard AdaLN-Zero Alignment

CPU 可运行的 DiT AdaLN-Zero 跨分片调制对齐模块，以及自动化数值对照测试集。
模块面向 Python/PyTorch CPU 训练宿主；`numpy_contract.py` 另提供仅依赖 NumPy 的独立显式反向对照器，用于无 PyTorch 环境下验证同一套切分和梯度归约契约。

## 解决的对齐问题

- 特征维 `D` 按 `1..8` 路切分；支持整除、非整除、自定义不均匀分片和零宽分片。
- 六个 AdaLN 调制向量按同一组特征边界切分：`shift_msa, scale_msa, gate_msa, shift_mlp, scale_mlp, gate_mlp`。
- 默认包含 DiT 风格的条件 SiLU；该激活在条件维上复制计算，不参与特征维分片。
- 跨分片 LayerNorm 使用全局总和与中心化平方和计算均值/方差，避免每个分片各自归一化。
- 时间步条件投影的分片权重按 `(6, d_s, C)` 组主序收集，再沿特征维拼接为完整 `(6D, C)` 梯度；偏置和条件输入梯度同样覆盖全部分片。
- AdaLN-Zero 零初始化与接近零门控场景均纳入十步训练轨迹对照。

## 文件结构

- `cross_shard_adaln/sharding.py`：分片计划、平衡切分和边界校验。
- `cross_shard_adaln/reference.py`：单副本标准 AdaLN-Zero 参考实现。
- `cross_shard_adaln/module.py`：跨分片前向、全局 LayerNorm、分片投影和梯度收集。
- `cross_shard_adaln/checks.py`：PyTorch 十步训练对照、误差报告和命令行入口。
- `cross_shard_adaln/numpy_contract.py`：NumPy 独立前向/反向 oracle。
- `tests/test_cross_shard_adaln.py`：PyTorch CPU pytest 对照集。
- `tests/test_numpy_alignment.py`：NumPy pytest 对照集和中心差分梯度检查。
- `scripts/run_numerical_checks.py`：无需 pytest 的 PyTorch 矩阵运行器。
- `scripts/run_numpy_alignment_check.py`：无需 PyTorch/pytest 的 NumPy 矩阵运行器。

## 安装与运行

```bash
python -m pip install -r requirements-test.txt
pytest -q
```

只运行 PyTorch 数值矩阵：

```bash
python scripts/run_numerical_checks.py --quick
python scripts/run_numerical_checks.py
```

只使用 NumPy 运行独立对照矩阵：

```bash
python scripts/run_numpy_alignment_check.py
python scripts/run_numpy_alignment_check.py --gate-scale 1e-8
```

验收阈值固定为最大绝对误差 `1e-6`。测试默认使用 `torch.float64`；NumPy 矩阵也验证过 `float32` 仍低于阈值。

## 编程接口

```python
import torch

from cross_shard_adaln import CrossShardAdaLNZero, SingleCopyAdaLNZero

D, C, B, L = 37, 12, 2, 4
reference = SingleCopyAdaLNZero(D, cond_dim=C, dtype=torch.float64)
sharded = CrossShardAdaLNZero(
    D,
    cond_dim=C,
    num_shards=8,
    dtype=torch.float64,
).load_reference(reference)

hidden = torch.randn(B, L, D, dtype=torch.float64)
condition = torch.randn(B, C, dtype=torch.float64)

reference_output = reference(hidden, condition)
sharded_output = sharded(hidden, condition)
```

两个模块默认启用条件 SiLU；传入 `use_silu_condition=False` 可直接对照 `Linear(C, 6D)` 投影契约。

十步训练轨迹、全部投影权重/偏置梯度、条件梯度和参数更新可通过一个用例复现：

```python
from cross_shard_adaln.checks import run_alignment_case

report = run_alignment_case(
    hidden_size=37,
    num_shards=8,
    steps=10,
    lr=0.05,
    optimizer_name="sgd",
    dtype=torch.float64,
)
assert report["passed"]
```

## 自动化覆盖

- `num_shards=1..8` 与 11 个大于 8 的素数维度组合，保证多路情况下均为非整除。
- `gate_scale=0, 1e-12, 1e-8` 的近零门控十步 Adam/SGD 轨迹。
- 自定义分片 `(1,3,6)`、`(2,3,4,3,5)`、八路上的非均衡尺寸以及 `(1,1,1,1,1,1,1,0)` 零宽分片。
- 每一步比较前向输出、六个调制向量、损失标量、投影权重梯度、偏置梯度、条件梯度和更新后参数。
- NumPy oracle 的完整投影梯度通过中心有限差分检查，误差约 `5e-10`。

在当前 CPU 验证环境中，`tests/test_numpy_alignment.py` 的 118 项测试全部通过；完整 88 用例 NumPy 矩阵的最大误差为 `4.44e-16` 量级。安装 PyTorch 后，`tests/test_cross_shard_adaln.py` 会执行对应的真实 autograd 对照集。

## 接入真实多路训练宿主

当前模块在单 CPU 进程内用分片列表模拟多路计算单元，适合作为数值契约和回归测试。接入真实分布式宿主时：

1. 使用同一个 `ShardPlan` 计算每路 `[offset, offset+d_s)` 边界。
2. 对跨分片 LayerNorm 的局部 `sum` 和 `sum(x^2)` 执行 `all_reduce`，再用全局 `D` 计算均值和方差。
3. 每路保存组主序的投影权重分片 `(6d_s, C)`；反向后用 `all_gather` 或等价拼接恢复完整投影梯度。
4. 条件输入梯度由各分片的 `W_s.T @ grad_mod_s` 求和得到，不能只保留单个分片的部分和。
