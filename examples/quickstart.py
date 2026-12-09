"""最小可运行示例：构造非均匀分片并对比稠密参考。"""

from __future__ import annotations

import torch

from ring_attention import dense_reference_attention, ring_attention


def main() -> None:
    torch.manual_seed(0)
    batch, heads, dim = 2, 4, 16
    split_lengths = [1, 3, 8, 12]  # 极度不均、含单元素极短块
    seq = sum(split_lengths)

    q = torch.randn(batch, heads, seq, dim, dtype=torch.float64, requires_grad=True)
    k = torch.randn_like(q, requires_grad=True)
    v = torch.randn_like(q, requires_grad=True)

    # 尾部 4 个位置为整块填充。
    valid_key_mask = torch.ones(batch, seq, dtype=torch.bool)
    valid_key_mask[:, -4:] = False

    out = ring_attention(
        q,
        k,
        v,
        split_lengths,
        causal=True,
        valid_key_mask=valid_key_mask,
    )
    ref = dense_reference_attention(
        q, k, v, causal=True, valid_key_mask=valid_key_mask
    )
    print("前向最大绝对误差:", (out - ref).abs().max().item())

    grad = torch.randn_like(out)
    out.backward(grad)
    print("q 梯度有限:", bool(torch.isfinite(q.grad).all()))


if __name__ == "__main__":
    main()
