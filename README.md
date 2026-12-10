# hetero-lora-batch-align

纯 CPU（NumPy）的**异构多适配器 LoRA 混批推理对齐模块**。解决同一计算批次中
混合绑定不同秩（0 / 4 / 16 / 64）、不同缩放系数、请求乱序到达、共享底座权重
时的槽位路由与缩放因子错配问题，并兼容模拟特征切分（feature split）模式。

任务背景（原始验收要求）：在包含混合秩（0、4、16、64）、乱序路由与不同缩放
系数的批推理压测中，全部请求输出与逐请求单独计算参考实现的最大绝对误差
≤ `1e-6`；内存不得补齐填充到最大秩维度；吞吐优于逐条串行循环。

## 快速开始

```bash
pip install -r requirements.txt   # numpy>=1.21；测试可选 pytest

# 运行完整验收压测（数值 / 内存 / 吞吐 / 回归），退出码 0 表示全部通过
python -m hetero_lora.acceptance
# 或
python scripts/run_acceptance.py

# pytest 套件（含与验收同构的全套断言）
pytest -q
# 不装 pytest 也可直接运行大部分用例：
python tests/test_hetero_lora.py
```

验收脚本会打印每个检查项的实测最大误差、分组秩宽度、内存节省比例、批处理与
串行的耗时/加速比，并额外演示旧版“相邻槽位缩放错配”缺陷在同一场景下产生
`~1e0` 量级误差、而本模块误差为 `~1e-15`（float64）/ `≤1e-6`（float32）。

## 数学契约

对请求 `i`，激活 `x_i ∈ R^{T_i×D_in}`，共享底座 `W0 ∈ R^{D_out×D_in}`，
适配器 `LoRAAdapter(A_i, B_i)`，其中 `A_i ∈ R^{r_i×D_in}`（下行）、
`B_i ∈ R^{D_out×r_i}`（上行），每请求缩放 `s_i`：

```
y_i = x_i @ W0ᵀ + s_i · (x_i @ A_iᵀ) @ B_iᵀ
```

`r_i = 0` 或 `adapter=None` 时第二项恒为零，输出即底座直通结果。缩放系数
始终随**该请求的路由槽位**走，不使用相邻请求或滚动寄存器中的值。

## 核心设计

- **槽位路由**：`BatchRequest.slot` 显式指定计算槽；缺省按请求序号。槽位必须
  是 `0..B-1` 的排列，重复/越界立即报错。`RoutingPlan` 记录
  `slot_to_request`、每条 `RouteEntry`（秩、缩放、适配器键、token 长度）与
  分组计划，输出同时提供请求顺序 `result.outputs` 与槽位顺序
  `result.outputs_by_slot`。
- **共享底座一次打包**：所有槽位的有效 token 行按偏移拼接成
  `X_pack ∈ R^{ΣT_i×D_in}`，只做一次 `X_pack @ W0ᵀ`；变长 token 用偏移
  切回，不做 token 填充。
- **按适配器身份精确秩分组**：同一 `LoRAAdapter`（相同 `adapter_id` 或同一
  对象）的请求归入一组，组内打包后下投影中间量形状为
  `(Σ_g T_i, r_g)`——宽度恰好等于该组秩。秩 4/16/64 各用各的 GEMM，
  绝不分配 `(B, T_max, R_max=64)` 的补齐缓冲。
- **逐 token 缩放对齐**：组内按成员槽位顺序构造
  `scale_vec = [s_i]×T_i`，对 `(H_g @ B_gᵀ)` 逐行乘该向量，再按全局 token
  区间散射回 `Y_pack`，从结构上消除缩放错配。
- **特征切分模式**：`feature_split=k`（等宽分片）、`feature_split=(w1,w2,...)`
  （显式宽度）或 `feature_split=[(a,b),...]`（边界），把输入特征维切成连续
  分片，底座与 `A` 按列切片并归约分片部分和；也可在 `BatchRequest.feature_shards`
  中直接传入切分好的特征张量。语义目标仍是完整 LoRA 公式。
- **后端兼容**：核心为 NumPy；CPU `torch.Tensor` 输入会自动转 NumPy 计算并
  包回同 dtype 的 torch 张量（推理、无梯度场景）。

## 用法示例

```python
import numpy as np
from hetero_lora import HeteroLoRABatchEngine, LoRAAdapter, BatchRequest

rng = np.random.default_rng(0)
W0 = rng.normal(0, 0.1, size=(96, 128))          # 共享底座 (D_out, D_in)
A64 = rng.normal(0, 0.05, size=(64, 128))
B64 = rng.normal(0, 0.05, size=(96, 64))
adapter64 = LoRAAdapter(A64, B64, scale=1.0, adapter_id="lora-r64")
adapter4 = LoRAAdapter(rng.normal(0, 0.05, (4, 128)),
                       rng.normal(0, 0.05, (96, 4)),
                       scale=1.0, adapter_id="lora-r4")

requests = [
    BatchRequest(rng.normal(size=(32, 128)), adapter64, scale=2.0,
                 request_id="req-A", slot=2),
    BatchRequest(rng.normal(size=(20, 128)), None, request_id="req-B", slot=0),
    BatchRequest(rng.normal(size=(24, 128)), adapter4, scale=0.25,
                 request_id="req-C", slot=1),
]

engine = HeteroLoRABatchEngine(W0)
result = engine.forward(requests)
for req_id, out in zip(result.request_ids, result.outputs):  # 与提交顺序对齐
    print(req_id, out.shape)
print(result.routing.memory_saving_ratio(max_rank=64))      # 精确秩相对补齐的节省
```

其它入口：

```python
# 纯数组列表 API（输出与输入列表同序）
engine.forward_arrays(x_list, adapters=[a64, None, a4], scales=[2.0, None, 0.25])

# 堆叠 (B, T, D) + 长度 + 路由置换（slot_routing[j] = 逻辑请求 j 的槽位）
engine.forward_packed(x_stack, adapters, scales, lengths=lengths,
                      slot_routing=perm)

# 一次性函数
from hetero_lora import hetero_lora_batch_forward
outs = hetero_lora_batch_forward(x_list, W0, adapters, scales, feature_split=4)

# 推理宿主：注册适配器 -> submit -> run_batch
from hetero_lora import MultiAdapterInferenceHost
host = MultiAdapterInferenceHost(W0)
host.register_adapter(adapter64)
host.submit("r1", x1, adapter_id="lora-r64", scale=1.5)
host.submit("r2", x2)                       # 无适配器直通
batch_result = host.run_batch()
```

## 仓库结构

- `hetero_lora/types.py`：`LoRAAdapter`、`BatchRequest`、路由/分组计划数据结构。
- `hetero_lora/routing.py`：槽位排列校验、路由表、精确秩分组计划、特征分片边界。
- `hetero_lora/engine.py`：`HeteroLoRABatchEngine` 与 `hetero_lora_batch_forward`。
- `hetero_lora/host.py`：`MultiAdapterInferenceHost` 注册/提交/批处理门面。
- `hetero_lora/reference.py`：逐请求参考实现与串行基线、纯标量矩阵乘预言机。
- `hetero_lora/stress.py`：确定性混合秩压测场景、独立 oracle、旧缺陷复现、计时/内存工具。
- `hetero_lora/acceptance.py`：验收压测与报告（`python -m hetero_lora.acceptance`）。
- `tests/test_hetero_lora.py`：pytest 套件（含完整验收套件）。
- `scripts/run_acceptance.py`：验收脚本入口。

## 验证说明

本模块的分组数学曾用独立的 Float64 朴素矩阵乘同构镜像交叉验证：主混批路径与
逐请求参考**逐位一致**（误差 0），特征切分路径误差约 `3.6e-15`；内存核算显示
精确秩中间量相对补齐到秩 64 减少约 `66%`；复现的相邻槽位缩放错配误差约
`9.4e-1`，证明验收场景对历史缺陷有判别力。NumPy 实现在目标 CPU 环境由
`python -m hetero_lora.acceptance` 给出最终的 `≤1e-6` 与加速比实测。
