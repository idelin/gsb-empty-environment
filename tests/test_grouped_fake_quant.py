import math

import pytest
import torch

from grouped_fake_quant import (
    GroupedMinMaxObserver,
    apply_qparams,
    calibrate_grouped,
    grouped_fake_quantize,
    stable_round,
)


def test_symmetric_qparams_and_shape():
    x = torch.tensor([[-2.0, -1.0, 0.0, 1.0, 2.0]])
    params = calibrate_grouped(x, group_size=5, symmetric=True)
    assert params.scale.numel() == 1
    assert torch.equal(params.zero_point, torch.zeros_like(params.zero_point))
    assert torch.allclose(
        params.scale, torch.tensor([2.0 / 127.0], dtype=params.scale.dtype)
    )


def test_asymmetric_full_range():
    x = torch.tensor([0.0, 1.0, 2.0, 3.0])
    params = calibrate_grouped(x, group_size=None, symmetric=False)
    assert params.quant_min == -128
    assert params.quant_max == 127
    assert torch.allclose(
        params.scale, torch.tensor([3.0 / 255.0], dtype=params.scale.dtype)
    )
    assert int(params.zero_point.item()) == -128


def test_all_zero_group_is_finite():
    x = torch.zeros(3, 8)
    params = calibrate_grouped(x, group_size=4, symmetric=True)
    assert torch.all(params.scale == 1.0)
    assert torch.equal(params.zero_point, torch.zeros_like(params.zero_point))
    fake = grouped_fake_quantize(x, group_size=4, symmetric=True)
    assert torch.equal(fake, torch.zeros_like(fake))


def test_non_divisible_group_boundary():
    x = torch.arange(10, dtype=torch.float32).reshape(2, 5)
    params = calibrate_grouped(x, group_size=4, symmetric=True)
    assert params.scale.numel() == math.ceil(5 / 4)
    fake = grouped_fake_quantize(x, group_size=4, symmetric=True)
    assert fake.shape == x.shape
    assert torch.isfinite(fake).all()


def test_stable_round_classifies_equal_ties_the_same_way():
    values = torch.tensor([0.5, 0.5 + 1e-8, 0.5 - 1e-8, 1.5 + 1e-8])
    rounded = stable_round(values, tie_eps=1e-6)
    assert torch.equal(rounded, torch.tensor([0.0, 0.0, 0.0, 2.0]))


def test_ste_passes_identity_gradient():
    x = torch.randn(2, 6, requires_grad=True)
    fake = grouped_fake_quantize(x, group_size=3)
    fake.sum().backward()
    assert x.grad is not None
    assert torch.equal(x.grad, torch.ones_like(x))


def test_observer_merge_with_padding_matches_global_calibration():
    global_x = torch.arange(20, dtype=torch.float32).reshape(2, 10)
    group_size = 4
    global_params = calibrate_grouped(global_x, group_size=group_size)

    shard_a = torch.cat(
        [global_x[0], torch.zeros(2, dtype=global_x.dtype)], dim=0
    )
    shard_b = torch.cat(
        [global_x[1], torch.zeros(2, dtype=global_x.dtype)], dim=0
    )
    mask_a = torch.tensor([True] * 10 + [False] * 2)
    mask_b = torch.tensor([True] * 10 + [False] * 2)

    observer = GroupedMinMaxObserver(group_size=group_size)
    observer.observe(shard_a, mask=mask_a)
    observer.observe(shard_b, mask=mask_b)
    merged = observer.qparams()

    assert torch.equal(merged.scale, global_params.scale)
    assert torch.equal(merged.zero_point, global_params.zero_point)
    assert merged.group_size == global_params.group_size

    global_fake = grouped_fake_quantize(global_x, group_size=group_size)
    fake_a = apply_qparams(shard_a, merged, mask=mask_a)
    fake_b = apply_qparams(shard_b, merged, mask=mask_b)
    local_fake = torch.stack([fake_a, fake_b])
    assert torch.equal(local_fake[:, :10], global_fake)


def test_observer_drops_only_trailing_full_padding_groups():
    global_x = torch.arange(12, dtype=torch.float32).reshape(2, 6)
    padded = torch.cat([global_x, torch.zeros(2, 6, dtype=global_x.dtype)], dim=1)
    mask = torch.tensor(
        [[True] * 6 + [False] * 6, [True] * 6 + [False] * 6]
    )
    observer = GroupedMinMaxObserver(group_size=4)
    observer.observe(padded, mask=mask)
    assert observer.qparams().scale.numel() == 2


def test_one_sided_outlier_remains_finite():
    x = torch.tensor([[-1000.0, -1.0, 0.0, 1.0]])
    fake = grouped_fake_quantize(x, group_size=4, symmetric=True)
    assert torch.isfinite(fake).all()
    assert torch.equal(fake, fake)
