#!/usr/bin/env python3
"""Throughput benchmark: heterogeneous routed batch vs tenant-split serial.

Example:
    python scripts/benchmark_hetero_lora.py --requests 1000 --tenants 16 \
        --tokens 64 --in-features 256 --out-features 256 --iters 20
"""

from __future__ import annotations

import argparse
import random
import statistics
import sys
import time
from pathlib import Path

import torch
import torch.nn as nn
import torch.nn.functional as F

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from hetero_lora_router import HeteroLoRARouter, LoRAAdapter, LoRARequest  # noqa: E402


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--requests", type=int, default=1000)
    parser.add_argument("--tenants", type=int, default=32)
    parser.add_argument("--tokens", type=int, default=16)
    parser.add_argument("--in-features", type=int, default=128)
    parser.add_argument("--out-features", type=int, default=128)
    parser.add_argument("--ranks", default="1,2,4,8")
    parser.add_argument("--scales", default="0.5,1.0,1.5,0.25")
    parser.add_argument("--warmup", type=int, default=5)
    parser.add_argument("--iters", type=int, default=30)
    parser.add_argument("--seed", type=int, default=20261209)
    parser.add_argument("--threads", type=int, default=0)
    parser.add_argument(
        "--mode", choices=("bypass", "merge", "both"), default="bypass"
    )
    parser.add_argument(
        "--train",
        action="store_true",
        help="time forward plus backward and gradient accumulation",
    )
    parser.add_argument(
        "--assert-speedup",
        type=float,
        default=0.0,
        help="fail if routed median speedup is below this factor",
    )
    return parser.parse_args()


def build_scenario(args: argparse.Namespace):
    torch.manual_seed(args.seed)
    rng = random.Random(args.seed)
    ranks = [int(value) for value in args.ranks.split(",") if value.strip()]
    scales = [float(value) for value in args.scales.split(",") if value.strip()]
    if not ranks or any(rank < 0 for rank in ranks):
        raise ValueError("--ranks must contain non-negative integers")

    base = nn.Linear(args.in_features, args.out_features, bias=True)
    with torch.no_grad():
        base.weight.normal_(0.0, 0.10)
        base.bias.normal_(0.0, 0.02)

    router = HeteroLoRARouter(args.in_features, args.out_features)
    for tenant_index in range(args.tenants):
        rank = ranks[tenant_index % len(ranks)]
        scaling = scales[tenant_index % len(scales)] if scales else 1.0
        adapter = LoRAAdapter(
            args.in_features,
            args.out_features,
            rank,
            scaling=scaling,
            initialize=False,
        )
        if rank > 0:
            with torch.no_grad():
                adapter.lora_A.normal_(0.0, 0.05)
                adapter.lora_B.normal_(0.0, 0.05)
        tenant_id = f"tenant-{tenant_index:03d}"
        adapter_id = f"{tenant_id}-adapter"
        router.register_tenant_adapter(tenant_id, adapter_id, adapter)

    empty_adapter = LoRAAdapter(
        args.in_features, args.out_features, rank=0, scaling=1.0
    )
    router.register_tenant_adapter(
        "tenant-empty", "adapter-empty-r0", empty_adapter
    )

    requests = []
    for request_index in range(args.requests):
        x = torch.randn(args.tokens, args.in_features) * 0.1
        if request_index % 20 == 0:
            adapter_id = None
            tenant_id = None
        elif request_index % 25 == 0:
            adapter_id = "adapter-empty-r0"
            tenant_id = "tenant-empty"
        else:
            tenant_index = rng.randrange(args.tenants)
            tenant_id = f"tenant-{tenant_index:03d}"
            adapter_id = f"{tenant_id}-adapter"
        requests.append(
            LoRARequest(
                request_id=f"request-{request_index:05d}",
                input=x,
                adapter_id=adapter_id,
                tenant_id=tenant_id,
            )
        )
    rng.shuffle(requests)
    return base, router, requests, ranks


def run_routed(requests, router, base, mode: str) -> float:
    result = router.route(
        requests,
        base_weight=base.weight,
        base_bias=base.bias,
        mode=mode,
    )
    return float(result.packed_output.sum())


def run_tenant_serial(requests, router, base, mode: str) -> float:
    groups: dict[str, list[LoRARequest]] = {}
    passthrough: list[LoRARequest] = []
    for request in requests:
        if request.adapter_id is None:
            passthrough.append(request)
        else:
            groups.setdefault(request.adapter_id, []).append(request)

    total = torch.zeros((), dtype=base.weight.dtype)
    with torch.no_grad():
        for adapter_id, group in groups.items():
            adapter = router.get_adapter(adapter_id)
            x = torch.cat([request.input for request in group], dim=0)
            if mode == "merge":
                if adapter.rank == 0:
                    y = base(x)
                else:
                    merged_weight = adapter.merged_weight(base.weight)
                    y = F.linear(x, merged_weight, base.bias)
            else:
                y = base(x)
                if adapter.rank > 0:
                    scale = (
                        group[0].scaling
                        if group[0].scaling is not None
                        else adapter.scaling
                    )
                    y = y + adapter.bypass(x, scaling=scale)
            total = total + y.sum()

        if passthrough:
            x = torch.cat([request.input for request in passthrough], dim=0)
            total = total + base(x).sum()
    return float(total)


def run_routed_train(requests, router, base, mode: str) -> float:
    router.zero_grad(set_to_none=True)
    base.zero_grad(set_to_none=True)
    result = router.route(
        requests,
        base_weight=base.weight,
        base_bias=base.bias,
        mode=mode,
    )
    loss = result.packed_output.pow(2).mean()
    loss.backward()
    return float(loss.detach())


def run_tenant_serial_train(requests, router, base, mode: str) -> float:
    router.zero_grad(set_to_none=True)
    base.zero_grad(set_to_none=True)
    groups: dict[str, list[LoRARequest]] = {}
    passthrough: list[LoRARequest] = []
    for request in requests:
        if request.adapter_id is None:
            passthrough.append(request)
        else:
            groups.setdefault(request.adapter_id, []).append(request)

    loss_sum = 0.0
    for adapter_id, group in groups.items():
        adapter = router.get_adapter(adapter_id)
        x = torch.cat([request.input for request in group], dim=0)
        if mode == "merge":
            if adapter.rank == 0:
                y = base(x)
            else:
                y = F.linear(
                    x, adapter.merged_weight(base.weight), base.bias
                )
        else:
            y = base(x)
            if adapter.rank > 0:
                scale = (
                    group[0].scaling
                    if group[0].scaling is not None
                    else adapter.scaling
                )
                y = y + adapter.bypass(x, scaling=scale)
        loss = y.pow(2).mean()
        loss.backward()
        loss_sum += float(loss.detach())

    if passthrough:
        x = torch.cat([request.input for request in passthrough], dim=0)
        loss = base(x).pow(2).mean()
        loss.backward()
        loss_sum += float(loss.detach())
    return loss_sum


def measure(function, warmup: int, iterations: int) -> tuple[float, float, list[float]]:
    for _ in range(warmup):
        function()
    samples = []
    for _ in range(iterations):
        start = time.perf_counter()
        function()
        samples.append(time.perf_counter() - start)
    return statistics.median(samples), min(samples), samples


def report_mode(mode: str, args, base, router, requests, train: bool = False) -> float:
    phase = "train forward+backward" if train else "inference forward"
    print(f"\n=== mode={mode} ({phase}) ===")
    if train:
        routed_median, routed_min, _ = measure(
            lambda: run_routed_train(requests, router, base, mode),
            args.warmup,
            args.iters,
        )
        serial_median, serial_min, _ = measure(
            lambda: run_tenant_serial_train(requests, router, base, mode),
            args.warmup,
            args.iters,
        )
    else:
        with torch.inference_mode():
            routed_median, routed_min, _ = measure(
                lambda: run_routed(requests, router, base, mode),
                args.warmup,
                args.iters,
            )
            serial_median, serial_min, _ = measure(
                lambda: run_tenant_serial(requests, router, base, mode),
                args.warmup,
                args.iters,
            )

    speedup = serial_median / routed_median
    routed_rps = args.requests / routed_median
    serial_rps = args.requests / serial_median
    routed_token_rps = args.requests * args.tokens / routed_median
    serial_token_rps = args.requests * args.tokens / serial_median

    print(
        f"routed      median={routed_median * 1000:8.2f} ms "
        f"min={routed_min * 1000:8.2f} ms "
        f"throughput={routed_rps:9.1f} requests/s "
        f"({routed_token_rps:,.0f} tokens/s)"
    )
    print(
        f"tenant-serial median={serial_median * 1000:8.2f} ms "
        f"min={serial_min * 1000:8.2f} ms "
        f"throughput={serial_rps:9.1f} requests/s "
        f"({serial_token_rps:,.0f} tokens/s)"
    )
    print(f"speedup: {speedup:.3f}x")
    if args.assert_speedup > 0 and speedup < args.assert_speedup:
        raise SystemExit(
            f"speedup {speedup:.3f}x is below required {args.assert_speedup:.3f}x"
        )
    return speedup


def main() -> int:
    args = parse_args()
    if args.threads > 0:
        torch.set_num_threads(args.threads)

    base, router, requests, ranks = build_scenario(args)
    print(f"PyTorch {torch.__version__}; CPU threads={torch.get_num_threads()}")
    print(
        f"requests={args.requests}, tenants={args.tenants}, tokens/request={args.tokens}, "
        f"features={args.in_features}x{args.out_features}, ranks={ranks}, "
        f"iterations={args.iters}"
    )

    modes = ("bypass", "merge") if args.mode == "both" else (args.mode,)
    speedups = [
        report_mode(mode, args, base, router, requests, train=args.train)
        for mode in modes
    ]
    print("\nBenchmark complete.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
