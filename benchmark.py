"""Benchmark: packed attention vs 3-D padded DenseMask baseline.

Compares wall time and peak RSS of the packed implementation against a
baseline that pads the batch to [batch, max_len, hidden] and builds an
explicit [batch, max_len, max_len] mask (the approach this module replaces).

Usage:  python3 benchmark.py
"""

from __future__ import annotations

import gc
import math
import os
import random
import resource
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import torch

from seqpack import PackedCausalSelfAttention, cu_seqlens_from_seqlens

HIDDEN = 256
NUM_HEADS = 8
NUM_KV_HEADS = 4
REPEATS = 3


def peak_rss_bytes() -> int:
    # ru_maxrss is in kilobytes on Linux, bytes on macOS.
    rss = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    return rss if sys.platform == "darwin" else rss * 1024


def dense_mask_baseline(module, x, cu_seqlens, grad_seed):
    """Padded [B, Lmax, H] attention with an explicit [B, Lmax, Lmax] mask."""
    lens = [int(b) for b in (cu_seqlens[1:] - cu_seqlens[:-1]).tolist()]
    bounds = [int(b) for b in cu_seqlens.tolist()]
    batch = len(lens)
    max_len = max(lens)
    head_dim = module.head_dim

    padded = x.new_zeros(batch, max_len, module.hidden_size)
    for i in range(batch):
        s, e = bounds[i], bounds[i + 1]
        padded[i, : e - s] = x[s:e]
    padded.requires_grad_(True)

    q = module.q_proj(padded).view(batch, max_len, module.num_heads, head_dim).transpose(1, 2)
    k = module.k_proj(padded).view(batch, max_len, module.num_kv_heads, head_dim).transpose(1, 2)
    v = module.v_proj(padded).view(batch, max_len, module.num_kv_heads, head_dim).transpose(1, 2)

    pos = torch.arange(max_len)
    cos, sin = module.rotary(pos)
    cos = cos.view(1, 1, max_len, head_dim)
    sin = sin.view(1, 1, max_len, head_dim)

    def rope(t):
        t1, t2 = t.chunk(2, dim=-1)
        return t * cos + torch.cat((-t2, t1), dim=-1) * sin

    q, k = rope(q), rope(k)
    groups = module.num_heads // module.num_kv_heads
    if groups != 1:
        k = k.repeat_interleave(groups, dim=1)
        v = v.repeat_interleave(groups, dim=1)

    scores = torch.matmul(q, k.transpose(-1, -2)) / math.sqrt(head_dim)
    causal = torch.triu(torch.ones(max_len, max_len, dtype=torch.bool), diagonal=1)
    key_pad = torch.arange(max_len)[None, :] >= torch.tensor(lens)[:, None]
    full_mask = causal[None, None, :, :] | key_pad[:, None, None, :]
    scores = scores.masked_fill(full_mask, float("-inf"))
    attn = torch.softmax(scores, dim=-1, dtype=torch.float32)
    out = torch.matmul(attn, v).transpose(1, 2).reshape(batch, max_len, -1)
    out = module.o_proj(out)

    pieces = [out[i, : lens[i]] for i in range(batch)]
    out_packed = torch.cat(pieces, dim=0)
    (out_packed * grad_seed).sum().backward()

    grad_packed = torch.cat([padded.grad[i, : lens[i]] for i in range(batch)], dim=0)
    return out_packed.detach(), grad_packed.detach()


def packed_forward(module, x, cu_seqlens, grad_seed):
    x = x.clone().requires_grad_(True)
    out = module(x, cu_seqlens)
    (out * grad_seed).sum().backward()
    return out.detach(), x.grad.detach()


def time_and_memory(fn, *args):
    gc.collect()
    best_time = float("inf")
    result = None
    for _ in range(REPEATS):
        start = time.perf_counter()
        result = fn(*args)
        best_time = min(best_time, time.perf_counter() - start)
    gc.collect()
    return result, best_time


def main():
    torch.manual_seed(0)
    module = PackedCausalSelfAttention(
        hidden_size=HIDDEN, num_heads=NUM_HEADS, num_kv_heads=NUM_KV_HEADS, bias=True
    )

    rng = random.Random(2024)
    lengths = [rng.randint(1, 16) for _ in range(28)]  # many short samples
    lengths += [rng.randint(256, 512) for _ in range(4)]  # few long ones (>>100x span)
    rng.shuffle(lengths)
    cu = cu_seqlens_from_seqlens(lengths)
    total = int(cu[-1])
    max_len = max(lengths)

    g = torch.Generator().manual_seed(7)
    x = torch.randn(total, HIDDEN, generator=g)
    grad_seed = torch.randn(total, HIDDEN, generator=g)

    print(f"samples={len(lengths)} total_tokens={total} "
          f"max_len={max_len} hidden={HIDDEN} heads={NUM_HEADS}")
    print(f"score-matrix elements: packed=sum(L^2)="
          f"{sum(l * l for l in lengths):,}  dense=B*Lmax^2={len(lengths) * max_len * max_len:,}")

    rss0 = peak_rss_bytes()
    (out_p, grad_p), t_packed = time_and_memory(packed_forward, module, x, cu, grad_seed)
    mem_packed = peak_rss_bytes() - rss0

    rss1 = peak_rss_bytes()
    (out_d, grad_d), t_dense = time_and_memory(
        dense_mask_baseline, module, x, cu, grad_seed
    )
    mem_dense = peak_rss_bytes() - rss1

    out_diff = (out_p - out_d).abs().max().item()
    grad_diff = (grad_p - grad_d).abs().max().item()
    print(f"\npacked vs dense: out_diff={out_diff:.3e} grad_diff={grad_diff:.3e}")
    assert out_diff <= 1e-5 and grad_diff <= 1e-5, "packed output diverges from dense baseline"

    print(f"\n{'impl':<10}{'time (best of %d)' % REPEATS:>20}{'peak RSS delta':>18}")
    print(f"{'packed':<10}{t_packed:>18.4f}s{mem_packed / 2**20:>15.1f} MB")
    print(f"{'dense':<10}{t_dense:>18.4f}s{mem_dense / 2**20:>15.1f} MB")
    if t_packed > 0 and mem_packed > 0:
        print(f"\nspeedup={t_dense / t_packed:.2f}x  "
              f"memory reduction={mem_dense / mem_packed:.2f}x")


if __name__ == "__main__":
    main()
