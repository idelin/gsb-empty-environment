import random

import pytest
import torch
import torch.nn as nn
import torch.nn.functional as F

from hetero_lora_router import (
    HeteroLoRARouter,
    LoRAAdapter,
    LoRARequest,
    merge_adapter_copy,
    merge_adapter_inplace,
    merged_adapter_context,
    merge_weights,
    unmerge_weights,
    route_lora_batch,
)


def make_fixture(seed: int = 20261209):
    torch.manual_seed(seed)
    random.seed(seed)
    in_features = 12
    out_features = 10

    base = nn.Linear(in_features, out_features, bias=True)
    with torch.no_grad():
        base.weight.normal_(0.0, 0.15)
        base.bias.normal_(0.0, 0.05)

    router = HeteroLoRARouter(in_features, out_features)
    specs = [
        ("tenant-a", "adapter-a-r2", 2, 0.70),
        ("tenant-b", "adapter-b-r4", 4, 1.25),
        ("tenant-c", "adapter-empty-r0", 0, 1.00),
        ("tenant-d", "adapter-d-r3", 3, -0.35),
    ]
    adapters = {}
    for tenant_id, adapter_id, rank, scaling in specs:
        adapter = LoRAAdapter(
            in_features, out_features, rank, scaling=scaling, initialize=False
        )
        if rank > 0:
            with torch.no_grad():
                adapter.lora_A.normal_(0.0, 0.08)
                adapter.lora_B.normal_(0.0, 0.08)
        router.register_tenant_adapter(
            tenant_id, adapter_id, adapter=adapter
        )
        adapters[adapter_id] = adapter

    requests = []
    for index in range(24):
        if index % 7 == 0:
            adapter_id = None
            tenant_id = None
        elif index % 11 == 0:
            adapter_id = "adapter-empty-r0"
            tenant_id = "tenant-c"
        else:
            tenant_id, adapter_id, _, _ = specs[index % 2]

        if index == 3:
            x = torch.randn(2, 3, in_features) * 0.2
        else:
            sequence_length = 1 + index % 5
            x = torch.randn(sequence_length, in_features) * 0.2

        requests.append(
            LoRARequest(
                request_id=f"request-{index:03d}",
                input=x,
                adapter_id=adapter_id,
                tenant_id=tenant_id,
            )
        )

    random.Random(seed + 1).shuffle(requests)
    return base, router, adapters, requests


def reference_forward(requests, base, router):
    outputs = {}
    for request in requests:
        output = base(request.input)
        if request.adapter_id is not None:
            adapter = router.get_adapter(request.adapter_id)
            output = output + adapter.bypass(
                request.input,
                scaling=request.scaling if request.scaling is not None else adapter.scaling,
            )
        outputs[request.request_id] = output
    return outputs


def test_mixed_order_outputs_and_grads_match_single_tenant_baseline():
    base, router, adapters, requests = make_fixture()

    reference_outputs = reference_forward(requests, base, router)
    reference_loss = torch.zeros(())
    for output in reference_outputs.values():
        reference_loss = reference_loss + output.pow(2).mean()
    reference_loss.backward()

    reference_adapter_grads = {}
    for adapter_id, adapter in adapters.items():
        reference_adapter_grads[adapter_id] = (
            adapter.lora_A.grad.detach().clone()
            if adapter.lora_A.grad is not None
            else None,
            adapter.lora_B.grad.detach().clone()
            if adapter.lora_B.grad is not None
            else None,
        )
    reference_base_weight_grad = base.weight.grad.detach().clone()
    reference_base_bias_grad = base.bias.grad.detach().clone()

    router.zero_grad(set_to_none=True)
    base.zero_grad(set_to_none=True)

    result = router.route(
        requests,
        base_weight=base.weight,
        base_bias=base.bias,
        mode="bypass",
    )

    assert len(result.outputs) == len(requests)
    for index, request in enumerate(requests):
        torch.testing.assert_close(
            result.outputs[index],
            reference_outputs[request.request_id],
            rtol=1e-6,
            atol=1e-6,
        )

    router_loss = sum(output.pow(2).mean() for output in result.outputs)
    router_loss.backward()

    for adapter_id, adapter in adapters.items():
        expected_a_grad, expected_b_grad = reference_adapter_grads[adapter_id]
        if expected_a_grad is None or expected_b_grad is None:
            assert adapter.lora_A.grad is None
            assert adapter.lora_B.grad is None
            continue
        if adapter.rank == 0:
            assert adapter.lora_A.grad is None
            assert adapter.lora_B.grad is None
            continue
        torch.testing.assert_close(
            adapter.lora_A.grad,
            expected_a_grad,
            rtol=1e-6,
            atol=1e-6,
        )
        torch.testing.assert_close(
            adapter.lora_B.grad,
            expected_b_grad,
            rtol=1e-6,
            atol=1e-6,
        )
        assert torch.isfinite(adapter.lora_A.grad).all()
        assert torch.isfinite(adapter.lora_B.grad).all()

    torch.testing.assert_close(
        base.weight.grad, reference_base_weight_grad, rtol=1e-6, atol=1e-6
    )
    torch.testing.assert_close(
        base.bias.grad, reference_base_bias_grad, rtol=1e-6, atol=1e-6
    )


def test_bypass_and_merge_modes_and_explicit_merge_weights_equivalent():
    base, router, adapters, requests = make_fixture(seed=4242)

    bypass = router.route(
        requests, base_weight=base.weight, base_bias=base.bias, mode="bypass"
    )
    merged = router.route(
        requests, base_weight=base.weight, base_bias=base.bias, mode="merge"
    )

    for index, request in enumerate(requests):
        torch.testing.assert_close(
            merged.outputs[index],
            bypass.outputs[index],
            rtol=1e-6,
            atol=1e-6,
        )

        if request.adapter_id is None:
            effective_weight = base.weight
        else:
            adapter = adapters[request.adapter_id]
            scaling = (
                request.scaling
                if request.scaling is not None
                else adapter.scaling
            )
            effective_weight = (
                base.weight
                if adapter.rank == 0
                else adapter.merged_weight(base.weight, scaling)
            )
        expected = F.linear(request.input, effective_weight, base.bias)
        torch.testing.assert_close(
            merged.outputs[index], expected, rtol=1e-6, atol=1e-6
        )


def test_request_permutation_is_stable_by_request_id():
    base, router, _, requests = make_fixture(seed=77)
    first = router.route(
        requests, base_weight=base.weight, base_bias=base.bias
    )
    permuted = list(reversed(requests))
    second = router.route(
        permuted, base_weight=base.weight, base_bias=base.bias
    )

    first_by_id = first.outputs_by_id
    second_by_id = second.outputs_by_id
    assert set(first_by_id) == set(second_by_id)
    for request_id, output in first_by_id.items():
        torch.testing.assert_close(
            second_by_id[request_id], output, rtol=1e-6, atol=1e-6
        )


def test_tenant_optimizer_update_does_not_touch_other_tenant():
    base, router, _, requests = make_fixture(seed=99)
    result = router.route(
        requests, base_weight=base.weight, base_bias=base.bias
    )
    loss = sum(output.pow(2).mean() for output in result.outputs)
    loss.backward()

    tenant_a_before = [
        parameter.detach().clone()
        for parameter in router.tenant_parameters("tenant-a")
    ]
    tenant_b_before = [
        parameter.detach().clone()
        for parameter in router.tenant_parameters("tenant-b")
    ]
    assert any(parameter.grad is not None for parameter in router.tenant_parameters("tenant-a"))

    optimizer_a = torch.optim.SGD(
        list(router.tenant_parameters("tenant-a")), lr=0.05
    )
    optimizer_a.step()

    tenant_a_after = list(router.tenant_parameters("tenant-a"))
    tenant_b_after = list(router.tenant_parameters("tenant-b"))
    for before, after in zip(tenant_a_before, tenant_a_after):
        assert not torch.equal(before, after)
    for before, after in zip(tenant_b_before, tenant_b_after):
        assert torch.equal(before, after)

    optimizers = router.build_tenant_optimizers(lr=1e-3)
    assert set(optimizers) == {
        "tenant-a",
        "tenant-b",
        "tenant-c",
        "tenant-d",
    }


def test_safe_merge_copy_inplace_context_and_double_merge_guard():
    torch.manual_seed(5)
    linear = nn.Linear(6, 4, bias=True)
    adapter = LoRAAdapter(6, 4, rank=2, scaling=0.8, initialize=False)
    with torch.no_grad():
        adapter.lora_A.normal_(0, 0.1)
        adapter.lora_B.normal_(0, 0.1)

    base_weight_before = linear.weight.detach().clone()
    expected_merged = merge_weights(linear.weight, adapter)
    copied = merge_adapter_copy(linear, adapter)
    torch.testing.assert_close(copied.weight, expected_merged, rtol=1e-6, atol=1e-6)
    torch.testing.assert_close(linear.weight, base_weight_before)

    delta = adapter.delta_weight()
    with merged_adapter_context(linear, adapter, adapter_key="test-adapter") as handle:
        torch.testing.assert_close(
            linear.weight, base_weight_before + delta, rtol=1e-6, atol=1e-6
        )
        assert handle.active

    assert not handle.active
    torch.testing.assert_close(linear.weight, base_weight_before, rtol=1e-6, atol=1e-7)
    assert handle.unmerge() is False

    handle = merge_adapter_inplace(linear, adapter, adapter_key="direct")
    with pytest.raises(RuntimeError, match="already merged"):
        merge_adapter_inplace(linear, adapter, adapter_key="direct")
    assert handle.unmerge() is True
    torch.testing.assert_close(linear.weight, base_weight_before, rtol=1e-6, atol=1e-7)

    decomposed = unmerge_weights(base_weight_before + delta, adapter)
    torch.testing.assert_close(decomposed, base_weight_before, rtol=1e-6, atol=1e-6)

    empty = LoRAAdapter(6, 4, rank=0, scaling=1.0)
    empty_handle = merge_adapter_inplace(linear, empty, adapter_key="empty")
    assert torch.equal(linear.weight, base_weight_before)
    empty_handle.unmerge()


def test_arbitrary_leading_shape_and_empty_batch():
    router = HeteroLoRARouter(5, 3)
    request = LoRARequest(
        "shaped", torch.randn(2, 4, 5), adapter=None
    )
    result = router.route(
        [request], base_weight=torch.randn(3, 5), base_bias=torch.zeros(3)
    )
    assert result.outputs[0].shape == (2, 4, 3)
    assert result.packed_output.shape == (8, 3)

    empty = router.route([])
    assert empty.outputs == []
    assert empty.packed_output.shape == (0, 3)


def test_direct_adapter_request_does_not_require_registration():
    base_weight = torch.randn(4, 3)
    adapter = LoRAAdapter(3, 4, rank=1, scaling=0.5, initialize=False)
    with torch.no_grad():
        adapter.lora_A.copy_(torch.ones(1, 3) * 0.1)
        adapter.lora_B.copy_(torch.ones(4, 1) * 0.1)
    request = LoRARequest("direct", torch.ones(2, 3), adapter=adapter)
    result = route_lora_batch([request], in_features=3, out_features=4, base_weight=base_weight)
    expected = F.linear(torch.ones(2, 3), base_weight) + adapter.bypass(
        torch.ones(2, 3)
    )
    torch.testing.assert_close(result.outputs[0], expected, rtol=1e-6, atol=1e-6)
