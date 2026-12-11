长上下文模型采用固定前导锚点令牌叠加 SlidingWindow 因果注意力，按序列切分到多路分片并行训练时，跨分片边界的查询位置在窗口重叠区频繁出现因果掩码泄漏或遗漏锚点权重，导致注意力输出与键值投影梯度偏离整段计算结果。请交付纯 CPU PyTorch 可导入的跨分片锚点滑窗注意力模块。要求在任意序列分片数、不可整除块长、窗口跨越多个分片及尾部全填充空分片下，前向输出与查询键值权重、输入梯度同单机整段参考的绝对和相对误差均不超 10⁻⁵；禁止在本地拼装整段全量注意力矩阵，单分片峰值内存受本地块长与窗口宽度严格限制，且保持块级并行吞吐。

---

## 交付物

- `cross_shard_anchor_swa/`：正式包。
  - `geometry.py`：锚点+滑窗因果掩码谓词、分片边界解析、跨分片键块规划（全局坐标，天然覆盖跨多个分片的窗口与尾部空分片）。
  - `kernel.py`：单分片固定 `q_block × kv_block` 瓦片的在线 softmax（Flash 式）可微内核，以及仅存允许对的 COO 注意力权重导出。
  - `store.py`：`ShardKVStore`，按全局区间从各分片 K/V 视图取块（跨分片键不拼接全量矩阵，且梯度可回传到属主分片）。
  - `functional.py`：`cross_shard_anchor_sliding_window_attention` 函数与分片列表入口 `cross_shard_attention_from_shards`。
  - `module.py`：`CrossShardAnchorSlidingWindowAttention`（无参数注意力模块）与 `AnchorSlidingWindowAttention`（含 Q/K/V/O 投影的可训练层）。
  - `reference.py`：单机整段稠密参考（仅用于校验，分片路径绝不调用）。
- `cross_shard_anchor_sliding_window_attention.py`、`solution.py`：根目录导入别名。
- `tests/test_cross_shard_anchor_swa.py`：等价性、权重、Q/K/V 与投影权重/输入梯度、布局、空分片、瓦片内存边界等检查。
- `run_checks.py`：无 pytest 依赖的检查运行器；`benchmark_shard_attention.py`：CPU 吞吐/瓦片规模基准。

## 掩码语义

全局位置 `i` 的查询对位置 `j` 的键可见当且仅当：

```text
j <= i  且 (j >= i - window + 1  或  j < anchor_len)
```

即 `[0, anchor_len)` 为固定前导锚点（attention sink），其余为宽度 `window`（含当前令牌）的因果滑窗；锚点区与窗口重叠时按并集去重，不会重复计权。

## 用法

```python
import torch
from cross_shard_anchor_swa import CrossShardAnchorSlidingWindowAttention

# q/k/v: (B, H, S, D)（也支持 (B,S,H,D)、(S,H,D)、(B,S,D)、(S,D)）
q = torch.randn(2, 8, 1024, 64)
k = torch.randn(2, 8, 1024, 64)
v = torch.randn(2, 8, 1024, 64)

attn = CrossShardAnchorSlidingWindowAttention(
    anchor_len=8, window=128,
    shard_size=256,      # 或 num_shards=4 / shard_sizes=[...]（可含 0）
    q_block=64, kv_block=128,
)
out, weights_coo = attn(q, k, v, return_attention_weights=True)
loss = out.sum()
loss.backward()         # q/k/v（以及投影层权重）梯度与整段参考一致
```

已分片训练可直接传每片 `(B,H,L_r,D)` 列表与全局 `bounds` 给 `forward_shards` / `cross_shard_attention_from_shards`。

## 验证

```bash
python run_checks.py        # 或 pytest -q
python benchmark_shard_attention.py --quick
```

测试在 fp32 下逐用例断言前向、COO 权重稠密化、Q/K/V 梯度、端到端投影层的输入与全部权重梯度对整段参考的绝对/相对误差均 `<= 1e-5`，并覆盖任意分片数、不可整除块长、窗口跨多分片、尾部零长空分片、`num_shards > S`、`q_block=kv_block=1` 极限瓦片与多种张量布局。算法几何与在线递推另经 float64 随机镜像（200+ 配置）对拍，误差约 `1e-15`。

## 内存边界

分片路径只分配 `q_block × kv_block` 的分数瓦片、`q_block × D` 的在线统计/输出累加器与 `kv_block × D` 的键值瓦片；不创建 `S × S` 矩阵，峰值与 `S` 解耦，仅由块长/窗口对应的瓦片尺寸决定。
