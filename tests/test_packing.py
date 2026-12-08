"""Correctness tests: packed execution vs per-sample independent reference.

Runs without pytest:  python3 tests/test_packing.py

For every configuration the packed forward output and first-order input
gradients must match the per-sample independent reference within 1e-6.
"""

from __future__ import annotations

import os
import random
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import torch

from seqpack import (
    PackedCausalSelfAttention,
    cu_seqlens_from_seqlens,
    position_ids_from_cu_seqlens,
)

TOL = 1e-6
HIDDEN = 64
NUM_HEADS = 4
NUM_KV_HEADS = 2


def make_module(seed: int = 0) -> PackedCausalSelfAttention:
    torch.manual_seed(seed)
    return PackedCausalSelfAttention(
        hidden_size=HIDDEN,
        num_heads=NUM_HEADS,
        num_kv_heads=NUM_KV_HEADS,
        rope_theta=10000.0,
        bias=True,
    )


def run_packed(module, x, cu, position_ids, grad_seed):
    x = x.clone().requires_grad_(True)
    out = module(x, cu, position_ids=position_ids)
    (out * grad_seed).sum().backward()
    return out.detach(), x.grad.detach()


def run_reference(module, x, cu, position_ids, grad_seed):
    """Executes every non-empty sample independently and stitches results."""
    bounds = [int(b) for b in cu.tolist()]
    out = torch.zeros_like(x)
    grad = torch.zeros_like(x)
    for i in range(len(bounds) - 1):
        s, e = bounds[i], bounds[i + 1]
        if e == s:
            continue
        xi = x[s:e].clone().requires_grad_(True)
        pos_i = None if position_ids is None else position_ids[s:e]
        oi = module(xi, torch.tensor([0, e - s]), position_ids=pos_i)
        (oi * grad_seed[s:e]).sum().backward()
        out[s:e] = oi.detach()
        grad[s:e] = xi.grad.detach()
    return out, grad


def check_case(name, module, lengths, position_ids=None, seed=0):
    g = torch.Generator().manual_seed(seed)
    cu = cu_seqlens_from_seqlens(lengths)
    total = int(cu[-1])
    x = torch.randn(total, HIDDEN, generator=g)
    grad_seed = torch.randn(total, HIDDEN, generator=g)

    out_p, grad_p = run_packed(module, x, cu, position_ids, grad_seed)
    out_r, grad_r = run_reference(module, x, cu, position_ids, grad_seed)

    out_diff = (out_p - out_r).abs().max().item() if total else 0.0
    grad_diff = (grad_p - grad_r).abs().max().item() if total else 0.0
    status = "OK " if (out_diff <= TOL and grad_diff <= TOL) else "FAIL"
    print(
        f"[{status}] {name:<42} tokens={total:<5} "
        f"out_diff={out_diff:.3e} grad_diff={grad_diff:.3e}"
    )
    assert out_diff <= TOL, f"{name}: forward diff {out_diff} > {TOL}"
    assert grad_diff <= TOL, f"{name}: input-grad diff {grad_diff} > {TOL}"


def main():
    module = make_module(seed=0)

    # Mixed lengths: empty slots, single-token fragments, 100x+ span.
    check_case("mixed: empty/single/256x span", module,
               [0, 1, 5, 256, 0, 3, 64, 1, 128, 7, 0, 2], seed=1)

    # Arbitrary concatenation orders of the same sample multiset.
    base_lengths = [1, 33, 2, 0, 128, 5, 1, 64, 0, 9]
    rng = random.Random(1234)
    for trial in range(4):
        shuffled = base_lengths[:]
        rng.shuffle(shuffled)
        check_case(f"shuffled order #{trial}", module, shuffled, seed=10 + trial)

    # Varying number of samples per batch.
    for n in (1, 2, 3, 5, 8, 13):
        lengths = [rng.randint(0, 96) for _ in range(n)]
        check_case(f"batch with {n} samples", module, lengths, seed=20 + n)

    # All-empty batch (zero total tokens) must not crash.
    check_case("all empty slots", module, [0, 0, 0], seed=40)

    # Single-token-only batch.
    check_case("only single-token fragments", module, [1, 1, 0, 1, 1], seed=41)

    # Extreme position ids: far beyond any fixed cache table (2**33+).
    lengths = [3, 0, 17, 1, 40]
    cu = cu_seqlens_from_seqlens(lengths)
    pos = position_ids_from_cu_seqlens(cu)
    offsets = torch.tensor([2**33 + 7, 0, 10**6, 2**31 - 1, 5])
    bounds = cu.tolist()
    pos_extreme = pos.clone()
    for i in range(len(bounds) - 1):
        pos_extreme[bounds[i]:bounds[i + 1]] += offsets[i]
    check_case("extreme position ids (2**33+)", module, lengths,
               position_ids=pos_extreme, seed=50)

    # Position reset sanity: first token of every sample must be position 0.
    cu = cu_seqlens_from_seqlens([4, 0, 1, 9])
    pos = position_ids_from_cu_seqlens(cu)
    assert pos.tolist() == [0, 1, 2, 3, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8]
    print("[OK ] position ids reset at every sample boundary")

    print("\nAll packed-vs-reference checks passed within 1e-6.")


if __name__ == "__main__":
    main()
