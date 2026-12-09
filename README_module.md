# 跨副本在线原型边缘均衡分配模块

仅依赖 CPU 版 PyTorch 与 Python 标准库的可导入模块，为自监督表征训练提供
跨副本在线 Sinkhorn 原型分配与数值对齐的反向传播。

## 解决的失效模式

- **仅局部均衡**：所有归一化因子都通过 all-reduce 在全局计算，行预算为
  `w_i / sum_all w`，列预算为统一的 `1/K`，分配结果与副本切分无关。
- **空副本 / 非均匀权重**：空副本只参与标量与 K 维边缘通信，损失为 0 且
  反向传播的集合通信序列仍与其他副本严格对齐；样本权重支持任意正值分布。
- **极低温度溢出**：整个 Sinkhorn 在对数域执行（log-sum-exp + 全局最大值
  平移），乘积域中 `Inf * 0 = NaN` 的问题不会出现，`T` 可低至 `1e-12` 及
  以下，极值相似度输入下所有前向/反向量保持有限。
- **截断全局归一化耦合**：all-reduce 由自定义 `autograd.Function` 实现，
  反向传播对上游梯度执行匹配的 all-reduce，全局归一化引入的跨副本耦合项
  完整保留；原型梯度再按 DDP 语义做一次显式同步。

## 包结构

- `online_proto/comm.py`：线程化虚拟通信组，只交换标量与 K 维向量，
  含载荷审计与可微 all-reduce。
- `online_proto/sinkhorn.py`：对数域跨副本 Sinkhorn 分配与加权交叉聚类损失。
- `online_proto/reference.py`：单机全批 float64 参考实现（同一数值序列）。
- `online_proto/runner.py`：1–8 路线程模拟器、不均匀切分（含空副本）、
  前向/反向与原型梯度同步。
- `tests/test_online_proto.py`：验收测试。
- `examples/basic_usage.py`：最小调用示例。
- `scratch/audit.js`：不依赖 PyTorch 的等价数值审计（Node 标准库），
  已验证切分不变性、含耦合的有限差分梯度与极端温度有限性。

## 内存与通信边界

- 任何副本都不会接收其他副本的特征或相似度行，全局 `N x K` 矩阵从不物化。
- Sinkhorn/损失阶段单条消息载荷 `<= K`（标量或 K 维边缘），
  单副本峰值内存为 `O(n_r * K + n_r * d + K * d)`，仅与本地样本数和原型数线性相关。
- 唯一的 `K*d` 消息是 DDP 式原型梯度同步，与样本总数无关。

## 运行验收

```bash
python tests/test_online_proto.py        # 或 python -m pytest tests/ -q
node scratch/audit.js                    # 无 PyTorch 环境时的数值审计
python examples/basic_usage.py
```

测试覆盖 1–8 路任意不均匀切分（强制空副本）、`1e6..1e-12` 跨数量级温度、
极值相似度（特征尺度至 `1e10`）、1/2/5/10 步均衡迭代、float32 与 float64
输入，并将分配矩阵、损失、骨干特征梯度与原型梯度与单机全批 float64 参考
按相对误差 `1e-5` 对齐。
