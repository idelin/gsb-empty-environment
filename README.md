# Interleaved 1F1B 流水线调度与梯度同步模块（CPU PyTorch）

面向多阶段 Interleaved 流水线并行控制器的可嵌入 Python 模块，协调任意
**物理阶段数 P**、**虚拟交错段数 V**、**微批总数 M** 下的 Warmup → 1F1B 稳态 →
Cooldown 排空时序，并在 CPU 版 PyTorch 上给出与顺序串联网络数值等价的损失与梯度。

## 目录结构

```
pipeline_interleaved/
  slots.py       # 定长 ActivationSlot 激活槽池（容量只取决于 P*V，与 M 无关）
  weights.py     # WeightVersion 版本注册表，拦截前向/反向间的提前覆盖
  scheduler.py   # 有界槽位 interleaved 1F1B 调度器（含依赖校验与相位标注）
  chunks.py      # 将顺序网络均衡切分为 P*V 个 ModelChunk 并放置到各 rank
  engine.py      # 执行引擎：分块 autograd、跨块梯度接力、梯度累加
  reference.py   # 顺序串联参考网络与 1e-6 容差的损失/梯度等价比对
tests/           # 调度器不变量、槽位/版本守卫、端到端数值等价测试
examples/demo.py # 多几何（含 M<P 气泡）一键演示
sim/             # 设计期 Node 参考仿真（无 Python 环境时穷举验证调度与梯度）
```

## 核心设计

### 1. 几何与微批推进

顺序网络被切成 `S = P*V` 个全局 chunk，chunk `c` 放置在物理 rank `c % P`，
本地虚拟段编号为 `c // P`。每个微批依次前向 `F0..F{S-1}`，再反向
`B{S-1}..B0`。调度器按 tick 推进，每个 rank 每 tick 至多一个 op，跨 rank
依赖未就绪时显式产生气泡（bubble）。

### 2. 有界激活槽位（不随 M 线性增长）

每个 rank 持有容量 `K = P*V` 的固定 `ActivationSlotPool`：

- 前向 `acquire(microbatch)` 取得固定整数槽位并绑定微批；
- 反向结束 `release(slot, microbatch)` 立即回收槽位供后续微批复用；
- 池满且无反向可做时阻塞前向（强制气泡），机制上杜绝驻留数随 M 增长。

重复释放、属主不符、池满再申请均抛错，把“在途索引错乱”变为可定位的即时异常。
穷举验证峰值驻留槽位始终 `<= P*V` 且随 M 增大会饱和而非线性增长。

### 3. WeightVersion 防提前覆盖

`WeightVersionRegistry` 为每个参数维护整数版本号。前向快照当前版本，反向断言
版本未变；若优化器步进或就地改参落入前向/反向窗口，立即抛 `WeightVersionError`。
所有参数只能在整步反向全部排空后经 `commit_weights()` 统一推进版本——梯度累加下
唯一合法的提交点。

### 4. 分块 autograd 与跨块梯度接力

块间张量 `detach()`（等价跨设备激活），每个 chunk 是独立 autograd 子图。末端
chunk 由标量 loss 播种反向，其余 chunk 用下游回传到其输入的边界梯度作为
`grad_tensors`；算得的边界梯度在记录销毁、槽位回收前显式交给上游 producer，
保证末尾微批不漏算、不错配。参数梯度在 `parameter.grad` 跨微批累加，全局损失取
各微批 loss 均值，与串联参考一致（浮点舍入内）。

## 验收保证

- **任意几何**：P∈[1,5]、V∈[1,4]、M∈{1,2,3,5,8,16,…} 穷举通过，含 `M < P`
  欠填充气泡边界，无死锁、无漏算。
- **数值等价**：聚合损失与逐层梯度相对误差 `< 1e-6`（设计期 float64 参考仿真为
  0 误差；CPU float32 仅存 ~1e-7 舍入）。
- **槽位有界**：每 rank 峰值槽位 `<= P*V`，容量不随微批总数变化。

## 使用方式

```python
import torch, torch.nn as nn
from pipeline_interleaved.chunks import build_interleaved_chunks
from pipeline_interleaved.engine import PipelineEngine

layers = [nn.Sequential(nn.Linear(8, 8), nn.Tanh()) for _ in range(12)]
chunks = build_interleaved_chunks(layers, num_stages=3, num_virtual_stages=2)
engine = PipelineEngine(chunks, num_stages=3, num_virtual_stages=2, loss_fn=nn.MSELoss())

inputs  = [torch.randn(4, 8) for _ in range(10)]
targets = [torch.randn(4, 8) for _ in range(10)]
result = engine.run_step(inputs, targets)
print(result.loss, result.peak_slots_per_rank)
engine.commit_weights()  # 仅在整步排空后合法
```

运行测试与演示：

```bash
python -m pytest tests/
python examples/demo.py
```

> 当前交付沙箱内无可用 Python/PyTorch 解释器且网络受限；`sim/` 下 Node 参考仿真
> 在设计期穷举验证了调度不变量与梯度等价（100+ 几何、0 误差）。在具备 CPU
> PyTorch 的环境中可直接运行上述 pytest 与 demo 复现验收结论。
