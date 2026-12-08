import math
from decimal import Decimal, localcontext

import pytest
import torch
import torch.nn.functional as F

from streaming_norm import (
    ShardedDim,
    StreamingLayerNorm,
    StreamingRMSNorm,
    streaming_layer_norm,
    streaming_norm,
    streaming_rms_norm,
)

DOUBLE = torch.float64


def _reference_layer_norm(x, weight=None, bias=None, eps=1e-5):
    xd = x.to(DOUBLE)
    mean = xd.mean(dim=-1, keepdim=True)
    variance = (xd - mean).square().mean(dim=-1, keepdim=True)
    y = (xd - mean) * torch.rsqrt(variance + eps)
    if weight is not None:
        y = y * weight.to(DOUBLE)
    if bias is not None:
        y = y + bias.to(DOUBLE)
    return y


def _reference_rms_norm(x, weight=None, bias=None, eps=1e-5):
    xd = x.to(DOUBLE)
    mean_square = xd.square().mean(dim=-1, keepdim=True)
    y = xd * torch.rsqrt(mean_square + eps)
    if weight is not None:
        y = y * weight.to(DOUBLE)
    if bias is not None:
        y = y + bias.to(DOUBLE)
    return y


def _exact_reference(x, weight=None, bias=None, eps=1e-5, norm_type="layer"):
    xd = x.to(DOUBLE)
    feature_dim = xd.shape[-1]
    lead_shape = xd.shape[:-1]
    rows = xd.reshape(-1, feature_dim)
    means = torch.empty(rows.shape[0], dtype=DOUBLE)
    scales = torch.empty(rows.shape[0], dtype=DOUBLE)
    for index, row in enumerate(rows):
        values = row.tolist()
        with localcontext() as context:
            context.prec = 80
            decimals = [Decimal(value) for value in values]
            mean = float(sum(decimals, Decimal(0)) / feature_dim)
            if norm_type == "layer":
                rounded_mean = Decimal(mean)
                variance = float(
                    sum(
                        (value - rounded_mean) ** 2 for value in decimals
                    )
                    / feature_dim
                )
                scales[index] = math.sqrt(variance + eps) ** -1
            else:
                mean_square = float(
                    sum((value * value for value in decimals), Decimal(0))
                    / feature_dim
                )
                scales[index] = math.sqrt(mean_square + eps) ** -1
        means[index] = mean
    mean = means.reshape(lead_shape + (1,))
    scale = scales.reshape(lead_shape + (1,))
    if norm_type == "layer":
        y = (xd - mean) * scale
    else:
        y = xd * scale
    if weight is not None:
        y = y * weight.to(DOUBLE)
    if bias is not None:
        y = y + bias.to(DOUBLE)
    return y


def _assert_close(actual, expected, rtol=1e-6, atol=1e-9):
    torch.testing.assert_close(
        actual.to(DOUBLE),
        expected.to(DOUBLE),
        rtol=rtol,
        atol=atol,
        equal_nan=True,
    )


@pytest.mark.parametrize("shards", [[1, 2, 7, 13, 64, 100, 70], [257]])
def test_layer_norm_forward_uneven_shards(shards):
    torch.manual_seed(7)
    x = torch.randn(4, 257, dtype=DOUBLE) * 10 + 3
    weight = torch.randn(257, dtype=DOUBLE)
    bias = torch.randn(257, dtype=DOUBLE)
    expected = F.layer_norm(x, (257,), weight, bias, 1e-5)
    actual = streaming_layer_norm(
        x, shards, weight, bias, 1e-5, max_shard_size=None
    )
    _assert_close(actual, expected, rtol=1e-6, atol=1e-8)


@pytest.mark.parametrize("shards", [[1, 2, 7, 13, 64, 100, 70], [257]])
def test_rms_norm_forward_uneven_shards(shards):
    torch.manual_seed(9)
    x = torch.randn(4, 257, dtype=DOUBLE) * 5 - 2
    weight = torch.randn(257, dtype=DOUBLE)
    bias = torch.randn(257, dtype=DOUBLE)
    expected = _reference_rms_norm(x, weight, bias, 1e-5)
    actual = streaming_rms_norm(
        x, shards, weight, bias, 1e-5, max_shard_size=None
    )
    _assert_close(actual, expected, rtol=1e-6, atol=1e-8)


@pytest.mark.parametrize("norm_type", ["layer", "rms"])
def test_backward_matches_full_tensor_autograd(norm_type):
    torch.manual_seed(11)
    x = torch.randn(3, 5, 129, dtype=DOUBLE)
    weight = torch.randn(129, dtype=DOUBLE)
    bias = torch.randn(129, dtype=DOUBLE)
    grad = torch.randn_like(x)
    shards = [3, 1, 8, 17, 32, 68]

    x_ref = x.clone().requires_grad_()
    weight_ref = weight.clone().requires_grad_()
    bias_ref = bias.clone().requires_grad_()
    if norm_type == "layer":
        y_ref = F.layer_norm(x_ref, (129,), weight_ref, bias_ref, 1e-5)
    else:
        y_ref = _reference_rms_norm(x_ref, weight_ref, bias_ref, 1e-5)
    y_ref.backward(grad)

    x_actual = x.clone().requires_grad_()
    weight_actual = weight.clone().requires_grad_()
    bias_actual = bias.clone().requires_grad_()
    kernel = streaming_layer_norm if norm_type == "layer" else streaming_rms_norm
    y_actual = kernel(
        x_actual, shards, weight_actual, bias_actual, 1e-5, max_shard_size=None
    )
    y_actual.backward(grad)

    _assert_close(x_actual.grad, x_ref.grad, rtol=1e-6, atol=1e-8)
    _assert_close(weight_actual.grad, weight_ref.grad, rtol=1e-6, atol=1e-8)
    _assert_close(bias_actual.grad, bias_ref.grad, rtol=1e-6, atol=1e-8)


@pytest.mark.parametrize("norm_type", ["layer", "rms"])
def test_jacobian_numerical_check(norm_type):
    torch.manual_seed(13)
    x = torch.randn(2, 6, dtype=DOUBLE, requires_grad=True)
    weight = torch.randn(6, dtype=DOUBLE, requires_grad=True)
    bias = torch.randn(6, dtype=DOUBLE, requires_grad=True)

    def fn(xx, ww, bb):
        if norm_type == "layer":
            return streaming_layer_norm(
                xx, [2, 1, 3], ww, bb, 1e-5, max_shard_size=None
            )
        return streaming_rms_norm(
            xx, [2, 1, 3], ww, bb, 1e-5, max_shard_size=None
        )

    assert torch.autograd.gradcheck(fn, (x, weight, bias), eps=1e-6, atol=1e-5)


@pytest.mark.parametrize("norm_type", ["layer", "rms"])
def test_large_offset_with_tiny_variance(norm_type):
    torch.manual_seed(17)
    x = 1e8 + 1e-4 * torch.randn(3, 41, dtype=DOUBLE)
    weight = torch.randn(41, dtype=DOUBLE)
    bias = torch.randn(41, dtype=DOUBLE)
    shards = [1, 4, 9, 13, 14]
    if norm_type == "layer":
        expected = _exact_reference(x, weight, bias, 1e-5, "layer")
        actual = streaming_layer_norm(
            x, shards, weight, bias, 1e-5, max_shard_size=None
        )
    else:
        expected = _exact_reference(x, weight, bias, 1e-5, "rms")
        actual = streaming_rms_norm(
            x, shards, weight, bias, 1e-5, max_shard_size=None
        )
    _assert_close(actual, expected, rtol=1e-6, atol=1e-8)


@pytest.mark.parametrize("norm_type", ["layer", "rms"])
def test_underflow_tail_and_single_element_shard(norm_type):
    torch.manual_seed(19)
    x = 1e-30 * torch.randn(2, 23, dtype=DOUBLE)
    x[:, -1] = 1e-38
    weight = torch.randn(23, dtype=DOUBLE)
    bias = torch.randn(23, dtype=DOUBLE)
    eps = 1e-60
    shards = [2, 3, 5, 7, 5, 1]
    if norm_type == "layer":
        expected = _exact_reference(x, weight, bias, eps, "layer")
        actual = streaming_layer_norm(
            x, shards, weight, bias, eps, max_shard_size=None
        )
    else:
        expected = _exact_reference(x, weight, bias, eps, "rms")
        actual = streaming_rms_norm(
            x, shards, weight, bias, eps, max_shard_size=None
        )
    _assert_close(actual, expected, rtol=1e-6, atol=1e-9)


def test_one_ulp_span_at_large_offset():
    offset = 1e8
    ulp = math.ulp(offset)
    x = offset + ulp * torch.arange(4, dtype=DOUBLE)
    weight = torch.randn(4, dtype=DOUBLE)
    bias = torch.randn(4, dtype=DOUBLE)
    values = x.tolist()
    mean = math.fsum(values) / len(values)
    variance = math.fsum((value - mean) ** 2 for value in values) / len(values)
    scale = math.sqrt(variance + 1e-30) ** -1
    expected = (x - mean) * scale * weight + bias
    actual = streaming_layer_norm(
        x, [1, 3], weight, bias, 1e-30, max_shard_size=None
    )
    _assert_close(actual, expected, rtol=1e-6, atol=1e-9)


@pytest.mark.parametrize("norm_type", ["layer", "rms"])
def test_zero_variance_constant_features(norm_type):
    x = torch.full((3, 17), 5.0, dtype=DOUBLE)
    weight = torch.randn(17, dtype=DOUBLE)
    bias = torch.randn(17, dtype=DOUBLE)
    shards = [1, 2, 4, 4, 6]
    if norm_type == "layer":
        expected = _exact_reference(x, weight, bias, 1e-5, "layer")
        actual = streaming_layer_norm(
            x, shards, weight, bias, 1e-5, max_shard_size=None
        )
    else:
        expected = _exact_reference(x, weight, bias, 1e-5, "rms")
        actual = streaming_rms_norm(
            x, shards, weight, bias, 1e-5, max_shard_size=None
        )
    _assert_close(actual, expected, rtol=1e-6, atol=1e-9)
    assert torch.isfinite(actual).all()


def test_sharded_dim_representations():
    dimension = ShardedDim.from_sizes(25, [7, 13, 5])
    assert dimension.ranges() == ((0, 7), (7, 20), (20, 25))
    assert dimension.boundaries == (0, 7, 20, 25)
    from_boundaries = ShardedDim.from_boundaries(25, [0, 7, 20, 25])
    assert from_boundaries.sizes == (7, 13, 5)
    from_ranges = ShardedDim(25, [(0, 7), (7, 20), (20, 25)])
    assert from_ranges.sizes == (7, 13, 5)


def test_no_full_width_concatenation(monkeypatch):
    monkeypatch.setattr(
        torch, "cat", lambda *args, **kwargs: (_ for _ in ()).throw(AssertionError())
    )
    x = torch.randn(3, 64, dtype=DOUBLE, requires_grad=True)
    out = streaming_layer_norm(
        x, [1, 2, 3, 4, 5, 6, 7, 8, 9, 19], max_shard_size=None
    )
    out.sum().backward()


def test_module_wrappers_and_non_last_dim():
    x = torch.randn(2, 5, 9, dtype=DOUBLE)
    module = StreamingLayerNorm(
        (5, 9), shard_sizes=[7, 11, 27], max_shard_size=None
    )
    y = module(x)
    expected = F.layer_norm(x, (5, 9), module.weight, module.bias, 1e-5)
    _assert_close(y, expected, rtol=1e-6, atol=1e-8)

    rms = StreamingRMSNorm(5, shard_sizes=[2, 1, 2], bias=False)
    z = torch.randn(4, 5, dtype=DOUBLE)
    y_rms = rms(z)
    expected_rms = _reference_rms_norm(z, rms.weight, None, 1e-5)
    _assert_close(y_rms, expected_rms, rtol=1e-6, atol=1e-8)


def test_non_last_normalized_dim_and_unified_entry_point():
    torch.manual_seed(23)
    x = torch.randn(9, 3, 7, dtype=DOUBLE)
    weight = torch.randn(9, dtype=DOUBLE)
    bias = torch.randn(9, dtype=DOUBLE)
    shards = [2, 3, 4]
    expected = F.layer_norm(
        x.movedim(0, -1), (9,), weight, bias, 1e-5
    ).movedim(-1, 0)
    actual = streaming_norm(
        x, shards, weight, bias, 1e-5, norm_type="layernorm", dim=0,
        max_shard_size=None,
    )
    _assert_close(actual, expected, rtol=1e-6, atol=1e-8)

    module = StreamingLayerNorm(9, shard_sizes=[2, 3, 4], dim=0)
    z = torch.randn(9, 3, dtype=DOUBLE)
    expected_z = F.layer_norm(
        z.movedim(0, -1), (9,), module.weight, module.bias, 1e-5
    ).movedim(-1, 0)
    _assert_close(module(z), expected_z, rtol=1e-6, atol=1e-8)
