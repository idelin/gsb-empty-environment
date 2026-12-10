#!/usr/bin/env python3
"""Acceptance checker for the padding-aligned decoder module.

Example:
    python scripts/verify_acceptance.py
    python scripts/verify_acceptance.py --batch-size 12 --iters 30 --min-speedup 2
"""

from __future__ import annotations

import argparse
import random
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

import torch  # noqa: E402

from padding_alignment import (  # noqa: E402
    AlignedDecoderModel,
    decode_step,
    forward_batch,
    single_sequence_forward,
)


VOCAB_SIZE = 64
D_MODEL = 96
NUM_LAYERS = 3
NUM_HEADS = 4
D_FF = 256
MAX_LENGTH = 512


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--batch-size", type=int, default=8)
    parser.add_argument("--max-length", type=int, default=MAX_LENGTH)
    parser.add_argument("--seed", type=int, default=20261211)
    parser.add_argument("--atol", type=float, default=1e-6)
    parser.add_argument("--decode-steps", type=int, default=3)
    parser.add_argument("--warmup", type=int, default=3)
    parser.add_argument("--iters", type=int, default=20)
    parser.add_argument("--min-speedup", type=float, default=2.0)
    parser.add_argument("--skip-benchmark", action="store_true")
    parser.add_argument("--device", default="cuda" if torch.cuda.is_available() else "cpu")
    return parser.parse_args()


def make_prompts(seed: int, batch_size: int, max_length: int) -> list[list[int]]:
    rng = random.Random(seed)
    lengths = [1, max_length]
    while len(lengths) < batch_size:
        lengths.append(rng.randint(1, max_length))
    prompts = []
    for length in lengths[:batch_size]:
        prompts.append([rng.randint(1, VOCAB_SIZE - 1) for _ in range(length)])
    return prompts


def make_model(device: str, dtype: torch.dtype) -> AlignedDecoderModel:
    torch.manual_seed(20261211)
    model = AlignedDecoderModel(
        vocab_size=VOCAB_SIZE,
        d_model=D_MODEL,
        num_layers=NUM_LAYERS,
        num_heads=NUM_HEADS,
        d_ff=D_FF,
        max_position=max(1024, MAX_LENGTH + 16),
        pad_token_id=0,
        eps=1e-6,
        rope_base=10000.0,
    )
    return model.to(device=device, dtype=dtype).eval()


def compare_prefill(
    model: AlignedDecoderModel,
    prompts: list[list[int]],
    padding_side: str,
    atol: float,
) -> dict[str, float]:
    with torch.inference_mode():
        batch = forward_batch(
            model,
            prompts,
            padding_side=padding_side,
            use_cache=True,
            return_rope=True,
        )
        references = [
            single_sequence_forward(
                model, prompt, use_cache=False, return_rope=True
            )
            for prompt in prompts
        ]

    errors = {
        "final_hidden": 0.0,
        "layer_hidden": 0.0,
        "rope_query": 0.0,
        "rope_key": 0.0,
        "logits": 0.0,
    }
    worst: dict[str, tuple[int, int]] = {}
    for row, prompt in enumerate(prompts):
        length = len(prompt)
        start = int(batch.plan.offsets[row].item())
        valid_columns = slice(start, start + length)
        comparisons = [
            (
                "final_hidden",
                batch.hidden_states[row, valid_columns],
                references[row].hidden_states[0],
                (row, length),
            ),
            (
                "logits",
                batch.logits[row, valid_columns],
                references[row].logits[0],
                (row, length),
            ),
        ]
        for layer_index in range(model.num_layers):
            comparisons.extend(
                [
                    (
                        "layer_hidden",
                        batch.layer_hidden_states[layer_index][row, valid_columns],
                        references[row].layer_hidden_states[layer_index][0],
                        (row, layer_index),
                    ),
                    (
                        "rope_query",
                        batch.rope_query[layer_index][row, valid_columns],
                        references[row].rope_query[layer_index][0],
                        (row, layer_index),
                    ),
                    (
                        "rope_key",
                        batch.rope_key[layer_index][row, valid_columns],
                        references[row].rope_key[layer_index][0],
                        (row, layer_index),
                    ),
                ]
            )
        for name, actual, expected, location in comparisons:
            error = float((actual - expected).abs().max().item())
            if error > errors[name]:
                errors[name] = error
                worst[name] = location

    print(f"\n[correctness] padding_side={padding_side}")
    for name, error in errors.items():
        location = worst.get(name, ("-", "-"))
        status = "PASS" if error <= atol else "FAIL"
        print(
            f"  {status} {name:14s} max_abs={error:.3e} "
            f"atol={atol:.0e} location={location}"
        )
    if any(error > atol for error in errors.values()):
        raise AssertionError(f"Prefill alignment mismatch for {padding_side}")
    return errors


def check_incremental(
    model: AlignedDecoderModel, prompts: list[list[int]], steps: int, atol: float
) -> float:
    max_error = 0.0
    with torch.inference_mode():
        batch = forward_batch(
            model, prompts, padding_side="left", use_cache=True, return_rope=True
        )
        serial = [
            single_sequence_forward(
                model, prompt, use_cache=True, return_rope=True
            )
            for prompt in prompts
        ]
        current_ids = batch.next_token_ids
        for step in range(steps):
            batch_step = decode_step(model, batch, current_ids, return_rope=True)
            serial_steps = []
            for row, result in enumerate(serial):
                serial_steps.append(
                    decode_step(
                        model,
                        result,
                        [int(current_ids[row].item())],
                        return_rope=True,
                    )
                )

            expected_positions = torch.tensor(
                [len(prompt) + step for prompt in prompts], device=model.device
            )
            assert torch.equal(batch_step.positions, expected_positions)
            stacked_hidden = torch.stack(
                [item.hidden_states[0] for item in serial_steps]
            )
            stacked_logits = torch.stack(
                [item.logits[0] for item in serial_steps]
            )
            max_error = max(
                max_error,
                float(
                    (batch_step.hidden_states - stacked_hidden)
                    .abs()
                    .max()
                    .item()
                ),
                float(
                    (batch_step.logits - stacked_logits).abs().max().item()
                ),
            )
            for layer_index in range(model.num_layers):
                query_ref = torch.stack(
                    [item.rope_query[layer_index][0] for item in serial_steps]
                )
                key_ref = torch.stack(
                    [item.rope_key[layer_index][0] for item in serial_steps]
                )
                max_error = max(
                    max_error,
                    float(
                        (batch_step.rope_query[layer_index] - query_ref)
                        .abs()
                        .max()
                        .item()
                    ),
                    float(
                        (batch_step.rope_key[layer_index] - key_ref)
                        .abs()
                        .max()
                        .item()
                    ),
                )
            current_ids = batch_step.next_token_ids

    print(
        f"\n[correctness] incremental steps={steps} max_abs={max_error:.3e} "
        f"atol={atol:.0e}"
    )
    if max_error > atol:
        raise AssertionError("Incremental decode alignment mismatch")
    return max_error


def synchronize(device: str) -> None:
    if device.startswith("cuda") and torch.cuda.is_available():
        torch.cuda.synchronize()


def run_benchmark(
    args: argparse.Namespace, prompts: list[list[int]]
) -> dict[str, float]:
    model = make_model(args.device, torch.float32)
    total_valid_tokens = sum(len(prompt) for prompt in prompts)

    with torch.inference_mode():
        for _ in range(args.warmup):
            forward_batch(
                model,
                prompts,
                padding_side="left",
                use_cache=False,
                return_rope=False,
                return_layer_hidden=False,
            )
            for prompt in prompts:
                single_sequence_forward(
                    model,
                    prompt,
                    use_cache=False,
                    return_rope=False,
                    return_layer_hidden=False,
                )

        synchronize(args.device)
        batch_start = time.perf_counter()
        for _ in range(args.iters):
            forward_batch(
                model,
                prompts,
                padding_side="left",
                use_cache=False,
                return_rope=False,
                return_layer_hidden=False,
            )
        synchronize(args.device)
        batch_elapsed = time.perf_counter() - batch_start

        synchronize(args.device)
        serial_start = time.perf_counter()
        for _ in range(args.iters):
            for prompt in prompts:
                single_sequence_forward(
                    model,
                    prompt,
                    use_cache=False,
                    return_rope=False,
                    return_layer_hidden=False,
                )
        synchronize(args.device)
        serial_elapsed = time.perf_counter() - serial_start

    batch_seconds_per_batch = batch_elapsed / args.iters
    serial_seconds_per_batch = serial_elapsed / args.iters
    speedup = serial_seconds_per_batch / batch_seconds_per_batch
    batch_tokens_per_second = total_valid_tokens * args.iters / batch_elapsed
    serial_tokens_per_second = total_valid_tokens * args.iters / serial_elapsed

    print("\n[throughput] float32 prefill, same weights and prompts")
    print(f"  device={args.device} torch={torch.__version__} threads={torch.get_num_threads()}")
    print(f"  batch sizes: B={len(prompts)}, valid_tokens={total_valid_tokens}, max_len={args.max_length}")
    print(f"  batch aligned : {batch_seconds_per_batch * 1000:8.2f} ms/batch "
          f"({batch_tokens_per_second:9.1f} tokens/s)")
    print(f"  serial loops  : {serial_seconds_per_batch * 1000:8.2f} ms/batch "
          f"({serial_tokens_per_second:9.1f} tokens/s)")
    print(f"  speedup       : {speedup:8.2f}x")
    if speedup < args.min_speedup:
        raise AssertionError(
            f"Batch speedup {speedup:.2f}x is below required {args.min_speedup:.2f}x"
        )
    return {
        "batch_ms": batch_seconds_per_batch * 1000,
        "serial_ms": serial_seconds_per_batch * 1000,
        "speedup": speedup,
        "batch_tokens_per_s": batch_tokens_per_second,
        "serial_tokens_per_s": serial_tokens_per_second,
    }


def main() -> int:
    args = parse_args()
    prompts = make_prompts(args.seed, args.batch_size, args.max_length)
    print("Padding-aligned decoder acceptance check")
    print(f"  prompts lengths: {[len(prompt) for prompt in prompts]}")
    print(f"  device: {args.device}")

    correctness_model = make_model(args.device, torch.float64)
    compare_prefill(correctness_model, prompts, "left", args.atol)
    compare_prefill(correctness_model, prompts, "right", args.atol)
    check_incremental(correctness_model, prompts, args.decode_steps, args.atol)

    if not args.skip_benchmark:
        run_benchmark(args, prompts)

    print("\nACCEPTANCE PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
