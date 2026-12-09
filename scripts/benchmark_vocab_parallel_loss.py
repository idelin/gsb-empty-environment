from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path

import torch
import torch.nn.functional as F

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from vocab_parallel_loss import split_vocab_sizes, vocab_parallel_loss


IGNORE_INDEX = -100


def reference_once(hidden, weights, targets, eps, z_weight):
    hidden_ref = hidden.detach().clone().requires_grad_(True)
    weight_refs = [weight.detach().clone().requires_grad_(True) for weight in weights]
    full_weight = torch.cat(weight_refs, dim=0)
    logits = hidden_ref @ full_weight.t()
    log_probs = F.log_softmax(logits, dim=-1)
    valid = targets != IGNORE_INDEX
    valid_count = int(valid.sum().item())

    if valid_count == 0:
        loss = torch.zeros((), dtype=hidden.dtype)
        loss.backward()
        return loss, hidden_ref.grad, [weight.grad for weight in weight_refs]

    target_log_probs = log_probs[valid, targets[valid]]
    mean_log_probs = log_probs[valid].mean(dim=-1)
    cross_entropy = -(
        (1.0 - eps) * target_log_probs + eps * mean_log_probs
    )
    log_partition = torch.logsumexp(logits, dim=-1)
    loss = cross_entropy.mean() + z_weight * log_partition[valid].square().mean()
    loss.backward()
    return loss.detach(), hidden_ref.grad, [weight.grad for weight in weight_refs]


def split_once(hidden, weights, targets, eps, z_weight):
    hidden_split = hidden.detach().clone().requires_grad_(True)
    weight_splits = [weight.detach().clone().requires_grad_(True) for weight in weights]
    loss = vocab_parallel_loss(
        hidden_split,
        weight_splits,
        targets,
        ignore_index=IGNORE_INDEX,
        label_smoothing=eps,
        z_loss_weight=z_weight,
    )
    loss.backward()
    return loss.detach(), hidden_split.grad, [weight.grad for weight in weight_splits]


def check_correctness(args):
    generator = torch.Generator().manual_seed(20261210)
    sizes = split_vocab_sizes(args.vocab_size, args.num_shards)
    hidden = torch.randn(args.tokens, args.hidden_size, generator=generator, dtype=args.dtype)
    weights = [
        torch.randn(width, args.hidden_size, generator=generator, dtype=args.dtype) * 0.25
        for width in sizes
    ]
    targets = torch.randint(0, args.vocab_size, (args.tokens,), generator=generator)
    targets[torch.rand(args.tokens, generator=generator) < 0.15] = IGNORE_INDEX

    ref_loss, ref_hidden_grad, ref_weight_grads = reference_once(
        hidden, weights, targets, args.label_smoothing, args.z_loss_weight
    )
    got_loss, got_hidden_grad, got_weight_grads = split_once(
        hidden, weights, targets, args.label_smoothing, args.z_loss_weight
    )

    assert torch.isfinite(got_loss)
    assert torch.isfinite(got_hidden_grad).all()
    assert all(torch.isfinite(grad).all() for grad in got_weight_grads)
    torch.testing.assert_close(got_loss, ref_loss, rtol=1e-5, atol=1e-5)
    torch.testing.assert_close(got_hidden_grad, ref_hidden_grad, rtol=1e-5, atol=1e-5)
    for got, ref in zip(got_weight_grads, ref_weight_grads):
        torch.testing.assert_close(got, ref, rtol=1e-5, atol=1e-5)
    print(f"correctness OK: loss={float(got_loss):.12g}")


def benchmark(args):
    generator = torch.Generator().manual_seed(42)
    sizes = split_vocab_sizes(args.vocab_size, args.num_shards)
    hidden = torch.randn(args.tokens, args.hidden_size, generator=generator, dtype=args.dtype)
    weights = [
        torch.randn(width, args.hidden_size, generator=generator, dtype=args.dtype) * 0.25
        for width in sizes
    ]
    targets = torch.randint(0, args.vocab_size, (args.tokens,), generator=generator)

    for _ in range(args.warmup):
        reference_once(hidden, weights, targets, args.label_smoothing, args.z_loss_weight)
        split_once(hidden, weights, targets, args.label_smoothing, args.z_loss_weight)

    start = time.perf_counter()
    for _ in range(args.iters):
        reference_once(hidden, weights, targets, args.label_smoothing, args.z_loss_weight)
    reference_seconds = (time.perf_counter() - start) / args.iters

    start = time.perf_counter()
    for _ in range(args.iters):
        split_once(hidden, weights, targets, args.label_smoothing, args.z_loss_weight)
    split_seconds = (time.perf_counter() - start) / args.iters

    ratio = split_seconds / reference_seconds
    print(
        f"V={args.vocab_size} K={args.num_shards} N={args.tokens} D={args.hidden_size} "
        f"dtype={args.dtype}: reference={reference_seconds * 1e3:.3f}ms "
        f"sharded={split_seconds * 1e3:.3f}ms ratio={ratio:.3f}"
    )
    if ratio > 1.5:
        raise SystemExit(f"performance ratio {ratio:.3f} exceeds 1.5")


def parse_dtype(value):
    return {"float32": torch.float32, "float64": torch.float64}[value]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--vocab-size", type=int, default=8192)
    parser.add_argument("--num-shards", type=int, default=8)
    parser.add_argument("--tokens", type=int, default=32)
    parser.add_argument("--hidden-size", type=int, default=128)
    parser.add_argument("--label-smoothing", type=float, default=0.1)
    parser.add_argument("--z-loss-weight", type=float, default=1e-4)
    parser.add_argument("--dtype", type=parse_dtype, default=torch.float32)
    parser.add_argument("--iters", type=int, default=5)
    parser.add_argument("--warmup", type=int, default=1)
    parser.add_argument("--skip-benchmark", action="store_true")
    args = parser.parse_args()
    check_correctness(args)
    if not args.skip_benchmark:
        benchmark(args)


if __name__ == "__main__":
    main()
