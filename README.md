长文本高效注意力训练框架在多路模拟分片上基于哈希分桶执行局部块内自注意力并允许跨分片共享桶边界时，测试发现相同输入在 2 路与 4 路分片下的输出隐状态与反传梯度在十步内即偏离单副本全量分桶参考实现，尤其在部分桶为空或单个桶跨越多路边界时偏差最为剧烈。

为该 Python 训练宿主交付纯中央处理器张量计算环境可运行的跨分片分桶注意力对齐模块，妥善处理空桶屏蔽与跨边界键归约。

要求多路分片前向输出及全部投影梯度与单副本集中式参考实现的最大绝对误差不超过百万分之一。

## 实现

核心实现在 `bucket_attention.py`。它只依赖 PyTorch，可直接在 CPU 张量上运行，
自动使用输入张量的 dtype 与 device。

```python
import torch
from bucket_attention import (
    CrossShardBucketAttention,
    CentralBucketAttention,
    cross_shard_bucket_attention,
    central_bucket_attention,
    hash_bucket_ids,
)

x = torch.randn(2, 64, 32)                 # [batch, seq, d_model]
input_ids = torch.randint(0, 1000, (2, 64))
model = CrossShardBucketAttention(32, 4, num_buckets=16)

out2 = model(x, input_ids=input_ids, num_shards=2)
out4 = model(x, input_ids=input_ids, num_shards=4)

# 与被优化的模块同样结构、初始化的单副本参考实现。
ref_model = CentralBucketAttention(32, 4, num_buckets=16)
ref_model.load_state_dict(model.state_dict())
ref = ref_model(x, input_ids=input_ids)

assert (out2 - ref).abs().max() <= 1e-6
assert (out4 - ref).abs().max() <= 1e-6
```

也可以直接传入已经投影好的 `q/k/v`，并显式给出桶编号：

```python
q = torch.randn(1, 2, 12, 8)               # [batch, heads, seq, head_dim]
k = torch.randn_like(q)
v = torch.randn_like(q)
bucket_ids = torch.randint(0, 7, (1, 12))  # 允许空桶、允许桶跨分片

out_ref = central_bucket_attention(q, k, v, bucket_ids)
out_shard = cross_shard_bucket_attention(q, k, v, bucket_ids, num_shards=4)
```

`cross_shard_bucket_attention` 也可以在 `q/k/v` 为逐分片张量列表时调用；
默认返回按原序列顺序拼接的全局结果，`return_shards=True` 时返回逐分片结果。
如果查询与键使用不同的桶编号（例如 LSH 中分别对 q/k 哈希），可通过
`key_bucket_ids=` 传入键侧桶编号；键桶为空时该查询输出为零。

空桶、全屏蔽行以及 `bucket_ids < 0` 的填充行输出为零，不会产生 NaN。
`key_padding_mask` / `query_padding_mask` 使用 `True = 忽略` 的 PyTorch 约定。
`causal=True` 时，因果屏蔽基于全局序列位置，而不是分片内局部位置。

## 测试

```bash
pytest -q
```
