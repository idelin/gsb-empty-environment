# 跨分片偏好对前向/反向数值对齐设计

## 1. 问题分解与失效模式

| 失效模式 | 根因 | 本模块的处理 |
| --- | --- | --- |
| 偏好边界损失漂移 | 各分片用**局部**有效对数做均值归一化 | 分片只回传局部损失**和**与有效对计数，分母统一使用全局有效对数（`loss.mean_over_global_pairs`） |
| 共享提示词元梯度泄露 | 提示/填充位置仍进入嵌入层与后续算子 | 前向在第一个参数化算子之前按布尔掩码 gather，仅有效响应词元入图；提示与填充位置脱离 autograd 图（双层屏蔽） |
| 分片拓扑梯度失配 | 不均匀/空分片、微批拆分导致缩放不一致 | 每个微批损失都按 `1/N_global_valid` 缩放后反传，梯度 all-reduce 求和；空/全无效分片提交显式零梯度桶 |
| 指数饱和 | 极端对数似然差触发 `exp` 上溢 | 损失恒等式 `-logsigmoid(x)=softplus(-x)`，由 PyTorch 稳定分支计算，`|x|~1e100` 仍有限 |
| 长度归一化偏置 | 参考模型冻结偏置按全局或填充位置折算 | 参考与策略共用同一掩码，按**每条响应本地有效词元数**归一化，无效位置从不参与 |
| 全局词表张量汇总 | 分片间交换 `[K, vocab]` 激活 | `TensorTransport` 对带词表尾维的张量直接拒绝；跨分片只传标量与参数形状梯度 |

## 2. 前向数学

对第 *i* 个偏好对，记策略与冻结参考在响应集合 `R` 上的目标词元对数概率和为
`log π_R`、`log π_ref,R`，有效词元数为 `n_R`。

长度归一化开关 `length_normalized`：

```
L_R(theta) = (1/n_R) * sum_{t in R} log pi_theta(y_t)      # 开关打开
L_R(theta) = sum_{t in R} log pi_theta(y_t)                # 开关关闭（参考侧同理）
```

DPO 边际与逐对损失：

```
m_i      = beta * ((L_chosen(theta) - L_rejected(theta))
                   - (L_chosen(ref)    - L_rejected(ref)))
loss_i   = softplus(-m_i)        # 等价 -logsigmoid(m_i)，饱和安全
```

全局损失只对**有效对**（两侧均至少含一个有效词元）求均值：

```
L_global = (1 / sum_s V_s) * sum_s sum_{i in shard s} loss_i
```

其中 `V_s` 是分片 *s* 的有效对数，由标量 all-reduce 汇总。因为每个有效对在
求和中恰好出现一次，且微批按样本顺序拼接，浮点加法次序与单机参考实现完全
一致——这是「置换/微批拆分零漂移（逐元素 `torch.equal`）」的来源。

## 3. 反向与缩放恒等式

单机参考：`L = (1/N) sum_i loss_i`，故 `grad L = (1/N) sum_i grad loss_i`。

分片 *s*、微批 *m* 上执行：

```
L_sm = (1/N_global) * sum_{i in (s,m)} loss_i
L_sm.backward()           # 本地累积 (1/N_global) * sum grad
```

梯度 all-reduce 求和后：

```
sum_s sum_m grad L_sm = (1/N_global) sum_i grad loss_i = grad L
```

空分片与全无效分片不构建任何图，提交与参数同形的零梯度桶参与集合通信。

每个 `ShardWorker` 持有独立的参数形状梯度缓冲：微批反传后立刻把
`param.grad` 累加进本地缓冲并清空模型 `.grad`，因此多个 worker 共享同一
模型实例时梯度也不会串扰；all-reduce 仅对各 worker 的本地缓冲求和。

## 4. 双层屏蔽与激活线性性

`PolicyLM.forward(ids, mask)` 的第一步是 `nonzero(mask)` 后 gather：

* `full_embeds` 在 `no_grad` 下查表，仅用于泄露检查，不连接图；
* `valid_embeds = embed(target_ids)` 在图内重新 gather，是唯一进入 MLP/LM head
  的输入隐藏态，形状 `[K, H]`，`K` 为本地有效词元数；
* logits 形状 `[K, vocab]`，峰值行数恰为 `K_chosen + K_rejected`，与本地有效
  词元数严格线性（测试中断言比值恒为 2.0），从不出现 `[B, T, vocab]`。

前向同时返回每个有效词元的扁平位置键 `row * T + column`。任意分片/置换下
收集到的输入隐藏态梯度都可用 `align_hidden_gradients` 按键排序，与单机参考
逐行对齐后再比较相对误差。

## 5. 模块布局

```
shard_dpo/
  data.py      PreferenceBatch、不均匀/空分片切分、置换
  model.py     float64 CPU PolicyLM、屏蔽 gather 前向、冻结参考拷贝
  loss.py      响应统计、softplus 饱和安全 DPO 损失、全局分母归约
  shard.py     ShardWorker、TensorTransport（词表张量禁令）、Coordinator
  reference.py 单机未切分双精度参考（独立代码路径）
tests/         unittest 验收套件 + 纯标准库饱和数学交叉验证
scripts/demo.py
```

## 6. 验收口径

* 1–8 路任意（含零尺寸）切分：损失与全部参数梯度相对误差 `<= 1e-5`；
* 输入隐藏态（`valid_embeds.grad`）逐分片拼接后与参考相对误差 `<= 1e-5`；
* 仅出现在提示/填充位置的词表行，嵌入梯度严格为零；无效对单独成组时结果
  与剔除该对的参考逐元素相等；
* 置换 + 微批拆分与单机参考 `torch.equal`（零漂移，而非仅容差内）；
* 头权重放大 4000 倍制造极端边际：损失/梯度全部有限且仍满足容差；
* 传输层拒绝任何尾维为词表大小的多维张量。
