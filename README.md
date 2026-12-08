分布式强化微调框架在多工作副本与多轮梯度累积间按 PromptGroupID 打散同一提示词对应的多条变长采样轨迹后，若各自在局部微批内估计奖励均值方差、按局部有效词元数平均损失，或提前在 PolicyRatio 策略与参考分布对数比率计算时物化全词表三维张量，会导致 GroupAdvantage 优势漂移、全等奖励组除零崩溃、空掩码副本梯度失衡以及显存击穿。请为该框架实现可导入的 Python 跨副本 GRPO 群组相对策略优化损失与梯度对齐模块（仅基于 CPU 版 PyTorch 与标准库），支持不规则组大小跨副本及跨微批精确归并归一化、ResponseMask 有效响应掩码与非对称填充隔离、裁剪替代目标、无偏 RefPolicyKL 参考分布散度约束及受限 VocabChunk 分块词表对数似然重算反传。多目标验收：任意副本数（1 至 8 路）、轨迹乱序打散、含空有效词元副本及零方差奖励组下，全局标量 TokenLoss 与全部策略网络及词嵌入梯度均与单机整批高精度基线保持十万分之一以内一致；计算期间严禁同时物化完整批次-序列-词表三维概率与梯度张量，峰值中间暂存仅与 VocabChunk 分块尺度成正比。

## 实现入口

- `grpo.py`：主模块，仅依赖 CPU PyTorch 与 Python 标准库。
- `cross_replica_grpo.py`、`grpo_cross_replica.py`、`solution.py`：兼容导入别名。
- `tests/test_grpo_cross_replica.py`：1–8 路、乱序、空掩码副本、零方差组、分块数值与梯度对齐测试。

最小调用方式：

```python
import torch
from grpo import GRPOConfig, GRPOShard, cross_replica_grpo_loss

shards = [
    GRPOShard(
        group_ids=["prompt-a", "prompt-b"],
        rewards=torch.tensor([0.1, 0.8], dtype=torch.float64),
        response_mask=mask_shard,
        input_ids=input_ids_shard,
        old_log_probs=old_logps_shard,
        ref_log_probs=ref_logps_shard,
        vocab_size=vocab_size,
        chunk_size=128,
    ),
    # 每个 replica / micro-batch 一个 shard；同一 PromptGroupID 可跨 shard。
]

result = cross_replica_grpo_loss(
    shards,
    policy=policy_model,
    config=GRPOConfig(clip_epsilon=0.2, kl_coef=0.04, vocab_chunk_size=128),
)
result.loss.backward()
```

如果 shard 已提供 `new_log_probs`，模块直接使用该张量；否则会通过
`policy.chunk_logits(input_ids, start, end)` 或 `backbone + lm_head` 适配器按
`VocabChunk` 重算选定目标词的对数似然。参考策略可传入 `ref_policy`，也可预计算
`ref_log_probs`。

## 数值口径

- 群组优势按全局 `PromptGroupID` 合并全部副本/微批奖励后计算总体均值和标准差；
  零方差组优势严格为零，组大小为 1 也不会使用无偏标准差的 `NaN`。
- 裁剪目标为 `min(exp(new-old) * A, clamp(exp(new-old), 1-eps, 1+eps) * A)`。
- 默认 `RefPolicyKL` 使用无偏 k3 估计：
  `exp(ref-logp - new-logp) - (ref-logp - new-logp) - 1`。
- 默认 `TokenLoss` 用所有 shard 的掩码分子之和除以全局有效响应词元数；空 shard
  贡献零分子且不会产生局部除零。也可选择 `normalization="trajectory_mean"`。
- 分块对数概率使用在线 LSE 合并；自定义反传逐 chunk 重算 logits 并返回精确
  chain-rule 梯度，前向和反向均不保存完整 `[B, T, V]` 概率/梯度。

## 验证

```bash
python -m unittest tests.test_grpo_cross_replica -v
# 或
pytest -q
```

测试使用 `float64` 随机小模型，将 1–8 路按行取模打散，并与单机全词表
`log_softmax + gather` 基线比较标量损失、全部参数和词嵌入梯度。
