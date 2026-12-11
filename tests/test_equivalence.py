from __future__ import annotations

import concurrent.futures
import math
import time

import pytest
import torch

from sharded_adamw import (
    GradScaler,
    LocalCollective,
    LocalCollectiveGroup,
    ShardedAdamW,
)

from .reference import (
    ReferenceAdamW,
    assert_optimizer_matches,
    fill_deterministic_grads,
)


def build_params(seed=7):
    generator = torch.Generator().manual_seed(seed)
    params = [
        torch.nn.Parameter(torch.randn(13, 17, generator=generator)),
        torch.nn.Parameter(torch.randn(31, generator=generator)),
        torch.nn.Parameter(torch.randn(5, 7, 11, generator=generator)),
        torch.nn.Parameter(torch.randn(64, generator=generator)),
        torch.nn.Parameter(torch.randn(3, 9, generator=generator)),
        torch.nn.Parameter(torch.randn(21, 2, generator=generator)),
        torch.nn.Parameter(torch.randn(128, generator=generator)),
        torch.nn.Parameter(torch.randn(2, 3, 5, generator=generator)),
    ]
    # Fully frozen parameters, including enough to leave an entire shard idle.
    for index in (1, 6):
        params[index].requires_grad_(False)
        params[index].grad = None
    return params


def clone_params(params):
    clones = []
    for param in params:
        clone = torch.nn.Parameter(param.detach().clone())
        clone.requires_grad_(param.requires_grad)
        clones.append(clone)
    return clones


@pytest.mark.parametrize("num_shards", range(1, 9))
def test_matches_global_reference_with_clipping_and_frozen_params(num_shards):
    params = build_params()
    reference_params = clone_params(params)

    reference = ReferenceAdamW(
        reference_params,
        lr=3e-3,
        betas=(0.8, 0.95),
        eps=1e-8,
        weight_decay=0.02,
        max_grad_norm=1.25,
    )
    sharded = ShardedAdamW(
        params,
        lr=3e-3,
        betas=(0.8, 0.95),
        eps=1e-8,
        weight_decay=0.02,
        max_grad_norm=1.25,
        num_shards=num_shards,
        shard_strategy="balanced",
    )

    for step in range(25):
        fill_deterministic_grads(reference_params, step)
        fill_deterministic_grads(params, step)
        reference.step()
        if step == 12:
            sharded.reshard((num_shards % 8) + 1, shard_strategy="balanced")
        sharded.step()
        assert reference.last_skip == sharded.last_skip
        assert_optimizer_matches(reference, sharded)

    # Check that a fully frozen shard has no state while active shards do.
    state_bytes = sharded.shard_state_nbytes()
    assert sum(state_bytes) > 0
    if len(state_bytes) > 1:
        assert min(state_bytes) < max(state_bytes)
    for index in (1, 6):
        assert not sharded.state.get(params[index])


@pytest.mark.parametrize("num_shards", [1, 2, 3, 5, 8])
def test_global_skip_on_one_nonfinite_shard(num_shards):
    params = build_params(seed=19)
    reference_params = clone_params(params)
    reference = ReferenceAdamW(
        reference_params,
        lr=1e-2,
        betas=(0.9, 0.99),
        weight_decay=0.01,
        max_grad_norm=0.75,
    )
    sharded = ShardedAdamW(
        params,
        lr=1e-2,
        betas=(0.9, 0.99),
        weight_decay=0.01,
        max_grad_norm=0.75,
        num_shards=num_shards,
    )

    for step in range(12):
        fill_deterministic_grads(reference_params, step)
        fill_deterministic_grads(params, step)
        before_state = {
            id(param): {
                key: value.detach().clone()
                for key, value in sharded.state.get(param, {}).items()
                if isinstance(value, torch.Tensor)
            }
            for param in params
        }
        before_params = [param.detach().clone() for param in params]
        if step in (4, 9):
            # Put the non-finite value on a parameter owned by a late shard.
            target = params[-1]
            target.grad = torch.zeros_like(target)
            target.grad.view(-1)[0] = float("nan")
        reference.step()
        sharded.step()
        assert reference.last_skip == sharded.last_skip
        assert_optimizer_matches(reference, sharded)

        if step in (4, 9):
            for param, old in zip(params, before_params):
                assert torch.equal(param.detach(), old)
            for param in params:
                old_state = before_state[id(param)]
                new_state = sharded.state.get(param, {})
                for key, value in old_state.items():
                    assert torch.equal(new_state[key], value)


def test_dynamic_loss_scaler_matches_reference_and_reshards():
    params = build_params(seed=31)
    reference_params = clone_params(params)
    reference = ReferenceAdamW(
        reference_params,
        lr=5e-3,
        betas=(0.9, 0.999),
        weight_decay=0.03,
        max_grad_norm=2.0,
    )
    sharded = ShardedAdamW(
        params,
        lr=5e-3,
        betas=(0.9, 0.999),
        weight_decay=0.03,
        max_grad_norm=2.0,
        num_shards=4,
    )
    scaler = GradScaler(
        init_scale=4096.0, growth_factor=2.0, backoff_factor=0.25,
        growth_interval=3,
    )

    for step in range(20):
        fill_deterministic_grads(reference_params, step)
        fill_deterministic_grads(params, step)
        if step == 7:
            # Simulate a scaled-gradient overflow in one owner shard.
            params[5].grad.view(-1)[3] = float("inf")
        if step == 7:
            reference_params[5].grad.view(-1)[3] = float("inf")

        for param in params:
            if param.grad is not None:
                param.grad.mul_(scaler.get_scale())

        scaler.step(sharded)
        scaler.update()
        reference.step()
        assert reference.last_skip == sharded.last_skip
        assert_optimizer_matches(reference, sharded)

    # Reshard the same global state into a different world size and continue.
    saved = sharded.state_dict()
    new_params = params
    new_sharded = ShardedAdamW(
        new_params,
        lr=5e-3,
        betas=(0.9, 0.999),
        weight_decay=0.03,
        max_grad_norm=2.0,
        num_shards=7,
    )
    new_sharded.load_state_dict(saved)
    new_scaler = GradScaler(
        init_scale=4096.0, growth_factor=2.0, backoff_factor=0.25,
        growth_interval=3,
    )
    new_scaler.load_state_dict(scaler.state_dict())

    for step in range(20, 28):
        fill_deterministic_grads(reference_params, step)
        fill_deterministic_grads(new_params, step)
        for param in new_params:
            if param.grad is not None:
                param.grad.mul_(new_scaler.get_scale())
        new_scaler.step(new_sharded)
        new_scaler.update()
        reference.step()
        assert reference.last_skip == new_sharded.last_skip
        assert_optimizer_matches(reference, new_sharded)


def _microbatch_grads(model, inputs, targets, splits, criterion):
    for param in model.parameters():
        param.grad = None
    chunks = torch.chunk(inputs, splits, dim=0)
    target_chunks = torch.chunk(targets, splits, dim=0)
    for chunk, target_chunk in zip(chunks, target_chunks):
        loss = criterion(model(chunk), target_chunk) / splits
        loss.backward()
    return [param.grad.detach().clone() for param in model.parameters()]


@pytest.mark.parametrize("splits", [1, 2, 5, 8, 16, 32])
def test_microbatch_split_equivalence(splits):
    torch.manual_seed(100 + splits)
    model = torch.nn.Sequential(
        torch.nn.Linear(6, 11),
        torch.nn.Tanh(),
        torch.nn.Linear(11, 3),
    )
    inputs = torch.randn(32, 6)
    targets = torch.randn(32, 3)
    criterion = torch.nn.MSELoss()

    full_grads = _microbatch_grads(model, inputs, targets, 1, criterion)
    split_grads = _microbatch_grads(model, inputs, targets, splits, criterion)
    for full, split in zip(full_grads, split_grads):
        assert torch.allclose(full, split, atol=1e-6, rtol=1e-6)

    reference_params = clone_params(list(model.parameters()))
    for param, grad in zip(reference_params, full_grads):
        param.grad = grad.clone()
    sharded = ShardedAdamW(
        model.parameters(),
        lr=2e-3,
        weight_decay=0.01,
        max_grad_norm=1.0,
        num_shards=6,
    )
    for param, grad in zip(model.parameters(), split_grads):
        param.grad = grad.clone()
    reference = ReferenceAdamW(
        reference_params,
        lr=2e-3,
        weight_decay=0.01,
        max_grad_norm=1.0,
    )
    reference.step()
    sharded.step()
    assert_optimizer_matches(reference, sharded)


def test_threaded_rank_local_collectives_do_not_gather_tensors():
    torch.set_num_threads(1)
    params = build_params(seed=77)
    reference_params = clone_params(params)
    reference = ReferenceAdamW(
        reference_params,
        lr=4e-3,
        betas=(0.85, 0.98),
        weight_decay=0.02,
        max_grad_norm=0.9,
    )
    world_size = 5
    group = LocalCollectiveGroup(world_size)
    collectives = [
        LocalCollective(world_size, rank, group=group)
        for rank in range(world_size)
    ]
    optimizers = [
        ShardedAdamW(
            params,
            lr=4e-3,
            betas=(0.85, 0.98),
            weight_decay=0.02,
            max_grad_norm=0.9,
            num_shards=world_size,
            shard_index=rank,
            collective=collectives[rank],
            shard_strategy="balanced",
        )
        for rank in range(world_size)
    ]

    for step in range(10):
        fill_deterministic_grads(reference_params, step)
        fill_deterministic_grads(params, step)
        reference.step()
        with concurrent.futures.ThreadPoolExecutor(max_workers=world_size) as pool:
            list(pool.map(lambda optimizer: optimizer.step(), optimizers))
        assert reference.last_skip == bool(optimizers[0].last_skip)
        for expected, actual in zip(reference.params, params):
            assert torch.allclose(expected, actual, atol=1e-6, rtol=1e-6)
    # State is physically distributed: each optimizer owns only its shard.
    # A shard containing exclusively frozen parameters legitimately has no
    # state at all.
    for rank, optimizer in enumerate(optimizers):
        for entry in optimizer._entries:
            if rank != optimizer._owner[entry.index]:
                assert entry.param not in optimizer.state
            elif entry.param.requires_grad:
                assert entry.param in optimizer.state


def test_per_shard_state_memory_scales_with_shard_count():
    params = [
        torch.nn.Parameter(torch.zeros(4096)) for _ in range(64)
    ]
    peaks = []
    for num_shards in (1, 2, 4, 8):
        optimizer = ShardedAdamW(
            params, lr=1e-3, num_shards=num_shards, shard_strategy="balanced"
        )
        fill_deterministic_grads(params, step=0)
        optimizer.step()
        peaks.append(max(optimizer.shard_state_nbytes()))

    # With equal-size parameters the balanced assignment is essentially exact.
    for num_shards, peak in zip((1, 2, 4, 8), peaks):
        expected = peaks[0] / num_shards
        assert peak <= expected * 1.10 + 1024


def test_foreach_batch_update_beats_per_parameter_loop():
    torch.set_num_threads(1)
    params = [torch.nn.Parameter(torch.zeros(512)) for _ in range(512)]
    for step in range(3):
        for index, param in enumerate(params):
            param.grad = torch.full_like(param, 0.01 * (index + 1))

    vectorized = ShardedAdamW(
        params, lr=1e-3, num_shards=4, foreach=True, max_grad_norm=None
    )
    scalar = ShardedAdamW(
        params, lr=1e-3, num_shards=4, foreach=False, max_grad_norm=None
    )

    def run(optimizer, steps):
        start = time.perf_counter()
        for _ in range(steps):
            optimizer.step()
        return time.perf_counter() - start

    run(vectorized, 10)
    run(scalar, 10)
    vectorized_time = run(vectorized, 30)
    scalar_time = run(scalar, 30)
    assert vectorized_time < scalar_time * 0.8, (
        f"foreach update was not faster: {vectorized_time:.4f}s vs "
        f"{scalar_time:.4f}s"
    )
