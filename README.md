MultiTenant 微调与服务引擎在同一推理和训练批次中混入携带不同 LowRank 秩配置与缩放系数的 Adapter 请求以及无适配器基线请求时，线上 Bypass 旁路叠加与线下 MergeWeights 权重合并两条路径常常出现输出偏差与梯度串扰。请编写供该引擎导入的 Python 异构多适配批路由模块（基于 CPU 版 PyTorch），统一支撑 LoRA 混编前向推理、权重安全合并拆解与多租户独立反传。多目标要求：任意请求乱序混编下的前向输出与各适配器梯度均同单租户逐条执行基线保持在百万分之一容差内，且合并推理模式与旁路模式数值等价；正确处理零秩空适配器与无适配直通请求，零串扰隔离各租户参数更新；在千条混编请求压测下 Throughput 明显优于按租户拆批串行执行。

# Implementation Guide

The deliverable is the root-level importable module `hetero_lora_router.py`,
with regression tests in `tests/`, a standalone validator in
`scripts/validate.py`, and a 1000-request benchmark in
`scripts/benchmark_hetero_lora.py`.

## Import

```python
from hetero_lora_router import (
    HeteroLoRARouter,
    LoRAAdapter,
    LoRARequest,
)
```

`MultiLoRALinear` is also provided as a wrapper around an engine-owned
`nn.Linear` base layer.

## Mixed Batch Routing

```python
import torch
import torch.nn as nn

from hetero_lora_router import HeteroLoRARouter, LoRAAdapter, LoRARequest

base = nn.Linear(128, 128, bias=True)
router = HeteroLoRARouter(128, 128)

router.register_tenant_adapter(
    tenant_id="tenant-a",
    adapter_id="a-r8",
    adapter=LoRAAdapter(128, 128, rank=8, scaling=0.5),
)
router.register_tenant_adapter(
    tenant_id="tenant-b",
    adapter_id="b-r16",
    adapter=LoRAAdapter(128, 128, rank=16, scaling=1.0),
)
router.register_tenant_adapter(
    tenant_id="tenant-empty",
    adapter_id="empty-r0",
    adapter=LoRAAdapter(128, 128, rank=0),
)

requests = [
    LoRARequest("req-1", torch.randn(32, 128), adapter_id="a-r8", tenant_id="tenant-a"),
    LoRARequest("req-2", torch.randn(16, 128), adapter_id="b-r16", tenant_id="tenant-b"),
    LoRARequest("req-3", torch.randn(8, 128), adapter_id="empty-r0", tenant_id="tenant-empty"),
    LoRARequest("req-4", torch.randn(4, 128)),
]

result = router.route(
    requests,
    base_weight=base.weight,
    base_bias=base.bias,
    mode="bypass",
)

loss = sum(output.pow(2).mean() for output in result.outputs)
loss.backward()

optimizer_a = torch.optim.AdamW(
    router.tenant_parameters("tenant-a"), lr=1e-4
)
optimizer_a.step()
```

`result.outputs[i]` is aligned with `requests[i]`; `result.packed_output`
contains all flattened token rows in request order. Request inputs may have
arbitrary leading dimensions such as `(batch, sequence, in_features)`.

## Numerical And Isolation Contract

- `mode="bypass"` computes the shared base linear once and evaluates LoRA deltas
  through exact-rank grouped batched GEMMs.
- `mode="merge"` evaluates `W_base + scale * B @ A` per routed slot and is
  checked against bypass and explicit merged weights at `1e-6` tolerance.
- Rank-zero adapters and requests without `adapter_id` are exact passthroughs.
- Each adapter owns separate `lora_A` and `lora_B` parameters; only selected
  adapter graphs are connected. `tenant_parameters(tenant_id)` and
  `build_tenant_optimizers()` enforce independent tenant updates.

## Safe Merge And Decomposition

```python
from hetero_lora_router import (
    merge_adapter_copy,
    merge_adapter_inplace,
    merged_adapter_context,
    unmerge_weights,
)

merged_linear = merge_adapter_copy(base, adapter)

handle = merge_adapter_inplace(base, adapter, adapter_key="tenant-a")
handle.unmerge()

with merged_adapter_context(base, adapter, adapter_key="tenant-a"):
    output = base(x)

base_weight = unmerge_weights(
    merged_linear.weight, adapter, scaling=adapter.scaling
)
```

In-place merge handles record a detached delta, reject duplicate active merges
for the same key, check finite values, and support idempotent unmerge.

## Validation And Benchmark

```bash
python scripts/validate.py
pytest -q

# Default: 1000 requests, 32 tenants, ranks 1/2/4/8, 16 tokens/request.
python scripts/benchmark_hetero_lora.py

python scripts/benchmark_hetero_lora.py \
  --requests 1000 --tenants 16 --tokens 64 \
  --in-features 256 --out-features 256 --iters 20

# Include forward + backward timing:
python scripts/benchmark_hetero_lora.py --train
```

The benchmark compares the packed router with a tenant-split serial baseline
that concatenates each tenant's requests and runs that tenant's base/adapter
GEMMs sequentially. Use `--assert-speedup 1.2` for a performance gate.

## Requirements

- Python 3.10+
- CPU PyTorch 2.x (`torch` is the only runtime dependency)
- pytest is optional for the repository test suite
