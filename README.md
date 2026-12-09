# 分页 KV 缓存与混编注意力宿主

本仓库提供可直接导入的 PyTorch CPU 实现：

- `PagedKVCache`：固定物理页池、任意逻辑页表顺序、引用计数、共享前缀、尾页 COW、精确页边界和零泄漏释放。
- `PagedAttention`：端到端处理变长 Prefill / Decode，按绝对位置应用 RoPE，按长度桶分组批处理并逐请求 masking。
- `paged_attention` / `mixed_attention_forward`：无状态底层接口，便于蒸馏教师或已有宿主集成。
- `PagedScheduler`：混合 Prefill / Decode、分块 Prefill、按优先级抢占及乱序完成。

## 快速使用

```python
import torch
from paged_attention import PagedAttention, PagedKVCache

cache = PagedKVCache(
    num_blocks=256,
    page_size=16,
    num_heads=8,
    head_dim=64,
)
attention = PagedAttention(num_heads=8, head_dim=64, rope_theta=10000.0)

request_id = cache.create_request("request-a")
out = attention(
    q_prefill,                  # [tokens, heads, head_dim]
    k_prefill,
    v_prefill,
    cache=cache,
    request_ids=["request-a"],
    positions=torch.arange(q_prefill.shape[0]),
)

# Decode 的 KV 由宿主模型产生；未传入新 KV 时读取已有缓存。
next_token = attention(
    q_decode,                   # [1, heads, head_dim]
    cache=cache,
    request_ids=["request-a"],
)

# 共享不定长系统提示前缀，并在尾页分叉写入。
branch_id = cache.fork("request-a", prefix_len=shared_prefix_len)
```

`PagedKVCache` 的物理页形状为
`[num_blocks, page_size, heads, head_dim]`。调用方可以随时用
`reorder_block_table(request_id, order)` 重排逻辑页表，缓存读写和 COW
始终按逻辑位置定位，不依赖物理页号连续。

## 无状态注意力

```python
from paged_attention import paged_attention

out = paged_attention(
    query,                      # [batch, seq, heads, dim] 或 [tokens, heads, dim]
    cache,
    request_ids=["a", "b"],
    query_lens=[1, 17],
)
```

也可以传入分开的物理页张量 `key_cache` / `value_cache`、`block_tables`、
`context_lens` 和 `query_lens`。分组桶使用每请求独立有效长度与因果
mask，较短请求不会被较长请求的 padding 污染。

## 调度

```python
from paged_attention import PagedScheduler, SchedulerConfig

scheduler = PagedScheduler(
    cache,
    SchedulerConfig(max_num_seqs=32, max_num_batched_tokens=4096),
)
scheduler.add_request("a", prompt_len=100, max_new_tokens=8)
batch = scheduler.schedule()
# 模型按 batch.request_ids / query_starts / query_lens 执行并写 KV
scheduler.advance(batch)
scheduler.preempt_request("a")   # 立即归还该分支全部物理页
```

## 验收

```bash
pytest -q
python benchmarks/benchmark_mixed.py --threads 1
```

测试覆盖 `page_size ∈ {1,2,3,5,7,8,16,32}`、乱序页表、共享前缀尾页
COW、单项元与长上下文混编、释放及抢占归零。转发路径与连续缓存参考的
默认误差阈值为 `3e-5`。基准脚本要求混编吞吐相对逐条执行达到 `2.5x`。
