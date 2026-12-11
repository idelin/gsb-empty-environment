"""Parity tests: distributed (gloo, CPU) vs single-process baseline.

Verifies that global loss, per-class pos/neg EMA statistics and logits
gradients match a single-machine baseline to <= 1e-6 relative error across
multiple steps and micro-batch accumulation, under:
  * arbitrary shard counts (world sizes 1, 2, 3, 5)
  * extreme long-tail positive distributions
  * all-negative shards
  * fully-masked (empty-valid) shards and zero-row shards

Run with:  python tests/test_distributed_parity.py
"""

import os
import sys
import tempfile

import torch
import torch.distributed as dist
import torch.multiprocessing as mp

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from asl_dist import AsymmetricMultiLabelLoss  # noqa: E402

NUM_CLASSES = 17
NUM_STEPS = 4
MICRO_BATCHES = 3
RTOL = 1e-6
ATOL = 1e-9


# ----------------------------------------------------------------------
# deterministic data generation (identical on every rank / in baseline)
# ----------------------------------------------------------------------
def shard_shape(step: int, micro: int, shard: int) -> int:
    """Rows for a shard; shard 2 of step 1 is a zero-row shard."""
    if step == 1 and shard == 2:
        return 0
    return 4 + ((step * 7 + micro * 3 + shard * 5) % 9)


def gen_shard(step: int, micro: int, shard: int):
    n = shard_shape(step, micro, shard)
    g = torch.Generator().manual_seed(1000 + step * 100 + micro * 10 + shard)
    logits = torch.randn(n, NUM_CLASSES, generator=g)
    # extreme long-tail: class c positive rate ~ 0.5 * 0.3**c
    probs = 0.5 * torch.pow(0.3, torch.arange(NUM_CLASSES, dtype=torch.float32))
    labels = (torch.rand(n, NUM_CLASSES, generator=g) < probs).float()
    mask = torch.rand(n, NUM_CLASSES, generator=g) < 0.8
    if shard == 1:
        labels.zero_()  # all-negative shard
    if step == 2 and shard == 0:
        mask.zero_()  # fully-masked shard
    return logits, labels, mask


def make_loss() -> AsymmetricMultiLabelLoss:
    return AsymmetricMultiLabelLoss(
        num_classes=NUM_CLASSES,
        gamma_pos=1.0,
        gamma_neg=4.0,
        clip=0.05,
        momentum=0.9,
        use_class_reweight=True,
    )


# ----------------------------------------------------------------------
# single-process baseline over the concatenated global batch
# ----------------------------------------------------------------------
def run_baseline(world_size: int):
    loss_fn = make_loss()
    losses, grads, stats = [], [], []
    for step in range(NUM_STEPS):
        step_logits = []
        for micro in range(MICRO_BATCHES):
            chunks = [
                gen_shard(step, micro, s)[0] for s in range(world_size)
            ]
            labels = torch.cat([gen_shard(step, micro, s)[1]
                                for s in range(world_size)])
            mask = torch.cat([gen_shard(step, micro, s)[2]
                              for s in range(world_size)])
            logits = torch.cat(chunks).requires_grad_(True)
            step_logits.append(logits)
            loss = loss_fn(logits, labels, mask) / MICRO_BATCHES
            loss.backward()
            losses.append(loss.detach() * MICRO_BATCHES)
        loss_fn.commit_step()
        grads.append(torch.cat([g.grad for g in step_logits]))
        stats.append((loss_fn.pos_counts().clone(), loss_fn.neg_counts().clone()))
        for t in step_logits:
            t.grad = None
    return losses, grads, stats


# ----------------------------------------------------------------------
# distributed worker
# ----------------------------------------------------------------------
def worker(rank: int, world_size: int, init_file: str) -> None:
    try:
        dist.init_process_group(
            "gloo", init_method="file://" + init_file,
            rank=rank, world_size=world_size,
        )
        loss_fn = make_loss()
        base_losses, base_grads, base_stats = run_baseline(world_size)

        for step in range(NUM_STEPS):
            step_logits = []
            for micro in range(MICRO_BATCHES):
                logits, labels, mask = gen_shard(step, micro, rank)
                logits = logits.clone().requires_grad_(True)
                step_logits.append(logits)
                loss = loss_fn(logits, labels, mask) / MICRO_BATCHES
                loss.backward()

                expected = base_losses[step * MICRO_BATCHES + micro]
                _check(loss.detach() * MICRO_BATCHES, expected,
                       f"loss step={step} micro={micro}")

            loss_fn.commit_step()

            # gradients: compare this rank's shard rows of the baseline grad
            got = torch.cat([t.grad for t in step_logits])
            # baseline packs micro-batches consecutively per step
            exp_rows = []
            for micro in range(MICRO_BATCHES):
                start = sum(
                    shard_shape(step, micro, s) for s in range(rank)
                ) + sum(
                    shard_shape(step, mm, s)
                    for mm in range(micro)
                    for s in range(world_size)
                )
                n = shard_shape(step, micro, rank)
                exp_rows.append(base_grads[step][start:start + n])
            expected_grad = torch.cat(exp_rows) if exp_rows else got
            _check(got, expected_grad, f"grad step={step}")

            pos, neg = base_stats[step]
            _check(loss_fn.pos_counts(), pos, f"pos_counts step={step}")
            _check(loss_fn.neg_counts(), neg, f"neg_counts step={step}")

            for t in step_logits:
                t.grad = None
        dist.destroy_process_group()
    except Exception as exc:  # noqa: BLE001
        print(f"[rank {rank}] {type(exc).__name__}: {exc}", flush=True)
        raise


def _check(got: torch.Tensor, expected: torch.Tensor, what: str) -> None:
    got = got.double()
    expected = expected.double()
    if got.shape != expected.shape:
        raise AssertionError(f"{what}: shape {got.shape} != {expected.shape}")
    diff = (got - expected).abs()
    tol = ATOL + RTOL * expected.abs()
    if bool((diff > tol).any()):
        bad = (diff - tol).argmax()
        raise AssertionError(
            f"{what}: max rel/abs violation {diff.max().item():.3e} "
            f"at flat idx {int(bad)} (got={got.flatten()[bad]:.8f}, "
            f"expected={expected.flatten()[bad]:.8f})"
        )


def run_world(world_size: int) -> None:
    tmpdir = os.environ.get("TMPDIR") or tempfile.gettempdir()
    init_file = tempfile.mktemp(prefix=f"asl_init_{world_size}_", dir=tmpdir)
    mp.spawn(worker, args=(world_size, init_file), nprocs=world_size, join=True)
    print(f"world_size={world_size}: OK")


if __name__ == "__main__":
    for ws in (1, 2, 3, 5):
        run_world(ws)
    print("all parity checks passed")
