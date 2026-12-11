# 混合并行 SwiGLU 门控前馈组件（纯 CPU / 仅依赖 PyTorch）

针对行列混合张量切分（TP）、序列维度切分（SP）与反向激活重计算同时启用
时的数值漂移问题，本组件在单进程内精确模拟 `TP x SP` 个 rank 的集合通信
语义，提供与单机未切分参考严格对齐的 SwiGLU 门控前馈实现。

## 数学定义

```
p = x @ W_gate^T          # 列切分（intermediate 维）
q = x @ W_up^T            # 列切分
h = silu(p) * q
y = h @ W_down^T          # 行切分（intermediate 维）
```

## 关键设计

- **行列混合 TP**：`W_gate/W_up` 沿 intermediate 维列切分，部分输出跨 TP
  all-reduce 求和；`W_down` 行切分，部分输出同样跨 TP all-reduce，行切分
  权重梯度在反向同步求和，避免分片边界不同步造成的误差累积。
- **序列并行 SP**：输入 token 沿序列维连续窄切片（`narrow`，零拷贝），
  列切分权重梯度跨 SP all-reduce；`balanced_partition` 采用“前若干分片多
  一个元素”约定，天然支持不可整除长度；空分片是零长度张量，矩阵乘对零
  长度维度合法，无需特判分支。
- **激活重计算**：前向为流式分块实现，任何时刻只存活一个块的门控激活，
  `save_for_backward` 仅保存输入与权重；反向逐块重建 `p/q/h` 并立即消费。
  SiLU 导数使用恒等式 `silu'(p) = silu(p) + sigmoid(-p)`，与 autograd
  的 `silu_backward` 数学等价。
- **块级矩阵批处理**：前向与反向所有 GEMM（含权重梯度 `g^T x` 累加）均
  按 token 维分块，吞吐只取决于块大小而与序列长度无关，块大小可任意配置
  （包括大于序列长度的退化情形）。
- **误差控制**：全程 float32 下对输出、三个投影权重梯度、输入梯度同时
  校验绝对误差、Frobenius 相对范数与显著元素逐元素相对误差，阈值 `1e-5`。

## 目录结构

```
hybrid_swiglu/
  partition.py   # 均衡切分 / 拼接（允许空分片）
  mesh.py        # 虚拟 TP x SP 网格与 all-reduce 通信模拟
  functional.py  # 分块前向、全缓存/重计算反向、自定义 autograd Function
  module.py      # 单机参考模块与混合并行模块编排
  memory.py      # 激活内存峰值追踪（weakref 记账，不干扰释放）
  metrics.py     # 绝对/相对误差度量与 1e-5 断言
tests/
  test_hybrid_swiglu.py   # unittest 套件
benchmark.py             # 误差/内存/吞吐命令行基准
```

## 使用方式

```python
import torch
from hybrid_swiglu import HybridParallelSwiGLU, SwiGLUFFN

reference = SwiGLUFFN(hidden_size=128, intermediate_size=256)
model = HybridParallelSwiGLU(
    hidden_size=128,
    intermediate_size=256,
    tp_size=4,
    sp_size=3,
    block_size=64,
    recompute=True,
)
model.load_from_reference(reference)

x = torch.randn(101, 128, requires_grad=True)       # 101 对 3 不可整除
y = model(x)
y.backward(torch.randn_like(y))
input_grad = model.input_grad()                     # 还原为单机形状
weight_grads = model.weight_grads()                 # 完整权重梯度字典
```

也可直接使用函数式接口：

```python
from hybrid_swiglu import swiglu_recompute, swiglu_fullcache
y = swiglu_recompute(x, w_gate, w_up, w_down, block_size=64)
```

## 测试与基准

```bash
python -m unittest tests.test_hybrid_swiglu -v
python benchmark.py --tokens 1024 --tp-size 4 --sp-size 3 --block-size 64
```

测试覆盖：任意 TP/SP 组合、不可整除序列与 intermediate 维、显式空分片与
全空输入、窄 intermediate 维多分片边界、块大小不变性、float64
`gradcheck`、3D 输入、重计算不缓存完整激活的标签断言，以及重计算峰值
内存低于全缓存 60% 的内存断言。
