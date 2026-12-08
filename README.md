长上下文微调引擎将多条变长（VariableLength）样本拼装成紧凑一维流执行 SequencePacking 后，边界位置经常发生 Attention 跨样本串扰、位置编码未按样本首部重置以及尾部残留污染下游输出。请实现供该微调引擎导入的 Python 打包注意力与旋转位置模块（仅用 CPU 版 PyTorch 与标准库），支持基于 CuSeqLen 的多样本边界描述、Causal 自回归运算、RoPE 旋转位置编码与反向梯度传播。验收须同时满足：任意样本拼接顺序及单批样本数变化时，每个有效词元的前向输出与一阶输入梯度同逐条独立执行参考结果偏差不超过十的负六次方；运行峰值内存与耗时相比三维补齐 DenseMask 基线明显下降，禁止构造全尺寸二维显式掩码矩阵；兼容零长度空样本槽、单词元片段、长度跨度百倍混排及超长 PositionID 极限索引。

## 实现说明

`seqpack` 包提供打包注意力与旋转位置编码模块，仅依赖 CPU 版 PyTorch 与标准库：

- `seqpack.PackedCausalSelfAttention`：对紧凑一维 token 流 `[total_tokens, hidden]` 按 `cu_seqlens` 描述的样本边界逐段执行 Causal 自注意力，杜绝跨样本串扰；只构造逐段 `L_i × L_i` 因果掩码，绝不构造全尺寸 `total × total` 二维显式掩码，峰值显存/内存为 `sum(L_i^2)` 量级，显著低于三维补齐 DenseMask 基线的 `batch × max_len^2`。
- `seqpack.RotaryEmbedding` / `apply_rotary_pos_emb`：RoPE 由显式 `position_ids` 驱动、按需即时计算（无固定尺寸 cos/sin 缓存表），支持任意大的 PositionID 极限索引；默认位置在每个样本首部重置为 0。
- `seqpack.cu_seqlens_from_seqlens` / `position_ids_from_cu_seqlens`：边界描述与位置 ID 构造工具，兼容零长度空样本槽与单词元片段。
- 全部算子可微分，反向梯度与逐条独立执行参考结果逐词元一致（偏差 ≤ 1e-6）。

### 用法

```python
import torch
from seqpack import PackedCausalSelfAttention, cu_seqlens_from_seqlens

module = PackedCausalSelfAttention(hidden_size=256, num_heads=8, num_kv_heads=4)

lengths = [5, 0, 1, 128]                 # 含空样本槽与单词元片段
cu_seqlens = cu_seqlens_from_seqlens(lengths)
x = torch.randn(int(cu_seqlens[-1]), 256, requires_grad=True)

out = module(x, cu_seqlens)              # [total_tokens, 256]
out.sum().backward()                     # 输入梯度经打包流正确回传
```

### 验证

```bash
python3 tests/test_packing.py   # 打包 vs 逐条独立参考：输出与输入梯度 ≤ 1e-6
python3 benchmark.py            # 对比三维补齐 DenseMask 基线的耗时与峰值内存
```
