偏好对齐训练管线将携带共享提示前缀与不等长正负应答对的样本拆分至多路工作分片并跨微批累积更新时，一旦某些分片仅含全屏蔽无效样本、正负应答在长度归一化与参考模型冻结偏置汇总处按局部有效对数折算，或在极端对数似然差区间直接触发指数饱和，就会引发偏好边界损失漂移、共享提示词元梯度泄露以及不同分片拓扑下策略参数梯度失配。请为该训练宿主实现仅基于 CPU 版 PyTorch 与标准库的可导入跨分片偏好对前向与反向数值对齐模块，支持任意不均匀分片、空分片、跨微批累积、共享前缀与填充词元双层屏蔽以及长度归一化开关。多目标验收：在 1 至 8 路任意切分、含全无效分片与极端对数似然动态范围下，全局偏好损失及策略输出层与输入隐藏态的全部梯度均与单机未切分双精度参考保持十万分之一以内相对误差，共享提示区及无效样本对策略参数的梯度贡献严格为零，跨分片置换与微批拆分不引入数值漂移；严禁在任一分片上汇总全局词表完整对数概率张量，单分片峰值中间激活与本地有效词元数呈线性关系。
# shard_dpo — 跨分片偏好对前向/反向数值对齐模块

仅依赖 CPU 版 PyTorch 与 Python 标准库（`>=3.10`），全部浮点运算使用
`torch.float64`。支持：

* 1–8 路及以上任意不均匀分片、空分片与全屏蔽（无效）分片；
* 跨微批梯度累积，微批/置换与单机未切分参考零漂移；
* 共享提示前缀与填充词元的双层布尔屏蔽，提示区梯度严格为零；
* 长度归一化开关，参考模型冻结偏置按每条响应本地有效词元折算；
* `softplus(-x)` 饱和安全 DPO 损失，极端对数似然差区间无上溢；
* 分片间禁止交换任何词表维张量，峰值激活与本地有效词元数线性。

## 快速开始

```python
from shard_dpo import PolicyLM, freeze_copy, Coordinator, build_shards
from shard_dpo.reference import run_unsharded_reference
from tests.synthetic import make_preference_batch

batch = make_preference_batch()
policy = PolicyLM(vocab_size=17, hidden_size=12)
reference = freeze_copy(policy)

ref = run_unsharded_reference(policy, reference, batch, beta=0.1)
shards = build_shards(batch, [3, 0, 4, 2, 1, 3])      # 含空分片
result = Coordinator(policy, reference, beta=0.1).run(
    shards, microbatch_sizes=[2, 1, 3, 1, 1, 2],
)
assert abs(result.loss - ref.loss) <= 1e-5 * abs(ref.loss)
```

## 测试

```bash
python -m unittest discover -s tests -v          # 需 CPU 版 torch
python -m unittest tests.test_numeric_stdlib -v  # 仅标准库，任何 Python 可跑
python scripts/demo.py
```

设计细节、失效模式对照表与数值恒等式见 `docs/DESIGN.md`。
