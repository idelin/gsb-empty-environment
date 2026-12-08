#!/usr/bin/env python3
"""Standalone numerical and isolation validation for hetero_lora_router.

Run with the CPU PyTorch environment:
    python scripts/validate.py
"""

from __future__ import annotations

import random
import sys
from pathlib import Path

import torch
import torch.nn as nn
import torch.nn.functional as F

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from hetero_lora_router import (  # noqa: E402
    HeteroLoRARouter,
    LoRAAdapter,
    LoRARequest,
    merged_adapter_context,
)


def build_validation_batch():
    torch.manual_seed(20261209)
    random.seed(20261209)

    in_features = 16
    out_features = 12
    base = nn.Linear(in_features, out_features, bias=True)
    with torch.no_grad():
        base.weight.normal_(0.0, 0.12)
        base.bias.normal_(0.0, 0.04)

    router = HeteroLoRARouter(in_features, out_features)
    specs = [
        ("tenant-a", "a-r2", 2, 0.70),
        ("tenant-b", "b-r4", 4, 1.25),
        ("tenant-c", "empty-r0", 0, 1.00),
        ("tenant-d", "d-r8", 8, -0.35),
        ("tenant-e", "e-r1", 1, 0.15),
        ("tenant-f", "f-r3", 3, 2.00),
    ]
    adapters = {}
    active_ids = []
    for tenant_id, adapter_id, rank, scaling in specs:
        adapter = LoRAAdapter(
            in_features, out_features, rank, scaling=scaling, initialize=False
        )
        if rank > 0:
            with torch.no_grad():
                adapter.lora_A.normal_(0.0, 0.06)
                adapter.lora_B.normal_(0.0, 0.06)
            active_ids.append(adapter_id)
        router.register_tenant_adapter(tenant_id, adapter_id, adapter)
        adapters[adapter_id] = adapter

    requests = []
    for index in range(48):
        if index % 9 == 0:
            adapter_id = None
            tenant_id = None
        elif index % 13 == 0:
            adapter_id = "empty-r0"
            tenant_id = "tenant-c"
        else:
            adapter_id = active_ids[index % len(active_ids)]
            tenant_id = next(
                tenant for tenant, aid, _, _ in specs if aid == adapter_id
            )

        if index == 5:
            x = torch.randn(2, 3, in_features) * 0.15
        else:
            x = torch.randn(1 + index % 6, in_features) * 0.15
        requests.append(
            LoRARequest(
                request_id=f"validation-{index:03d}",
                input=x,
                adapter_id=adapter_id,
                tenant_id=tenant_id,
            )
        )

    random.Random(987654).shuffle(requests)
    return base, router, adapters, requests


def reference_outputs(requests, base, router):
    outputs = {}
    for request in requests:
        output = base(request.input)
        if request.adapter_id is not None:
            adapter = router.get_adapter(request.adapter_id)
            scale = (
                request.scaling
                if request.scaling is not None
                else adapter.scaling
            )
            output = output + adapter.bypass(request.input, scaling=scale)
        outputs[request.request_id] = output
    return outputs


def check_numeric_contract() -> None:
    base, router, adapters, requests = build_validation_batch()

    expected_outputs = reference_outputs(requests, base, router)
    reference_loss = torch.zeros(())
    for output in expected_outputs.values():
        reference_loss = reference_loss + output.pow(2).mean()
    reference_loss.backward()

    expected_grads = {}
    for adapter_id, adapter in adapters.items():
        expected_grads[adapter_id] = (
            None if adapter.lora_A.grad is None else adapter.lora_A.grad.detach().clone(),
            None if adapter.lora_B.grad is None else adapter.lora_B.grad.detach().clone(),
        )
    expected_base_weight_grad = base.weight.grad.detach().clone()
    expected_base_bias_grad = base.bias.grad.detach().clone()

    router.zero_grad(set_to_none=True)
    base.zero_grad(set_to_none=True)

    bypass = router.route(
        requests, base_weight=base.weight, base_bias=base.bias, mode="bypass"
    )
    for index, request in enumerate(requests):
        torch.testing.assert_close(
            bypass.outputs[index],
            expected_outputs[request.request_id],
            rtol=1e-6,
            atol=1e-6,
            msg=f"bypass output mismatch for {request.request_id}",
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
            msg=f"merge/bypass mismatch for {request.request_id}",
        )
        if request.adapter_id is None:
            effective_weight = base.weight
        else:
            adapter = adapters[request.adapter_id]
            effective_weight = (
                base.weight
                if adapter.rank == 0
                else adapter.merged_weight(base.weight)
            )
        expected_merged = F.linear(
            request.input, effective_weight, base.bias
        )
        torch.testing.assert_close(
            merged.outputs[index],
            expected_merged,
            rtol=1e-6,
            atol=1e-6,
            msg=f"merge weight mismatch for {request.request_id}",
        )

    router_loss = sum(output.pow(2).mean() for output in bypass.outputs)
    router_loss.backward()

    for adapter_id, adapter in adapters.items():
        expected_a, expected_b = expected_grads[adapter_id]
        if expected_a is None:
            assert adapter.lora_A.grad is None
            assert adapter.lora_B.grad is None
            continue
        torch.testing.assert_close(
            adapter.lora_A.grad, expected_a, rtol=1e-6, atol=1e-6,
            msg=f"A gradient mismatch for {adapter_id}",
        )
        torch.testing.assert_close(
            adapter.lora_B.grad, expected_b, rtol=1e-6, atol=1e-6,
            msg=f"B gradient mismatch for {adapter_id}",
        )

    torch.testing.assert_close(
        base.weight.grad,
        expected_base_weight_grad,
        rtol=1e-6,
        atol=1e-6,
        msg="base weight gradient mismatch",
    )
    torch.testing.assert_close(
        base.bias.grad,
        expected_base_bias_grad,
        rtol=1e-6,
        atol=1e-6,
        msg="base bias gradient mismatch",
    )
    print("[ok] mixed order outputs, merge/bypass equivalence, per-adapter grads")


def check_tenant_update_isolation() -> None:
    base, router, _, requests = build_validation_batch()
    result = router.route(
        requests, base_weight=base.weight, base_bias=base.bias
    )
    loss = sum(output.pow(2).mean() for output in result.outputs)
    loss.backward()

    tenant_a = "tenant-a"
    tenant_b = "tenant-b"
    before_b = [p.detach().clone() for p in router.tenant_parameters(tenant_b)]
    optimizer_a = torch.optim.SGD(
        list(router.tenant_parameters(tenant_a)), lr=0.05
    )
    optimizer_a.step()
    after_b = list(router.tenant_parameters(tenant_b))
    for before, after in zip(before_b, after_b):
        assert torch.equal(before, after), "tenant-b parameters changed during tenant-a update"

    optimizers = router.build_tenant_optimizers(lr=1e-3)
    assert set(optimizers) == {
        "tenant-a",
        "tenant-b",
        "tenant-c",
        "tenant-d",
        "tenant-e",
        "tenant-f",
    }
    print("[ok] independent tenant optimizer updates and parameter isolation")


def check_merge_lifecycle() -> None:
    torch.manual_seed(7)
    linear = nn.Linear(8, 5)
    adapter = LoRAAdapter(8, 5, rank=2, scaling=0.6, initialize=False)
    with torch.no_grad():
        adapter.lora_A.normal_(0, 0.05)
        adapter.lora_B.normal_(0, 0.05)

    original = linear.weight.detach().clone()
    with merged_adapter_context(linear, adapter, adapter_key="lifecycle") as handle:
        assert torch.allclose(
            linear.weight,
            original + adapter.delta_weight(),
            rtol=1e-6,
            atol=1e-6,
        )
    assert handle.unmerge() is False
    torch.testing.assert_close(linear.weight, original, rtol=1e-6, atol=1e-7)

    empty = LoRAAdapter(8, 5, rank=0)
    with merged_adapter_context(linear, empty, adapter_key="empty"):
        assert torch.equal(linear.weight, original)
    print("[ok] reversible merge/unmerge and zero-rank merge no-op")


def main() -> int:
    print(f"Python {sys.version.split()[0]}")
    print(f"PyTorch {torch.__version__}; CPU threads={torch.get_num_threads()}")
    check_numeric_contract()
    check_tenant_update_isolation()
    check_merge_lifecycle()
    print("VALIDATION PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
