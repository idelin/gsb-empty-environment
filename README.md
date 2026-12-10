# Padding-Aligned Decoder Batch Inference

This repository delivers a dynamic left/right padding alignment module for a
Python decoder inference host using RoPE and LayerNorm. It keeps every valid
token on its own unpadded causal position, so a one-token prompt in a batch
with a 512-token companion produces the same valid hidden states and RoPE
vectors as an independent single-sequence reference.

## Alignment Invariants

- Prompt-local positions start at `0` for every sequence. Left padding changes
  the padded column but never shifts the valid token's RoPE position.
- The prefill attention mask is the conjunction of the key-padding mask and a
  column-wise causal mask. Padding slots are blocked for every valid query.
- Valid token IDs and positions are packed before embedding/projection/LayerNorm
  hot paths. The packed result is scattered back to a `[B, L, D]` batch tensor
  only for API output.
- KV caches are compact per row. The first generated token uses position
  `len(prompt)`; each synchronized decode step advances every row by one.
- Both `"left"` and `"right"` padding are supported. An already merged padded
  batch can be repaired from `input_ids` plus `attention_mask`.

## Package Layout

- `padding_alignment/planning.py`: framework-neutral plan, masks, local
  position IDs, packed segments and padded-batch repair.
- `padding_alignment/torch_alignment.py`: RoPE, LayerNorm decoder layer/model,
  masked batch attention, packed prefill, compact KV cache and incremental
  decoding.
- `tests/test_padding_alignment.py`: pytest correctness and incremental cache
  tests, including `[1, 512]` mixed batches and both padding sides.
- `scripts/verify_acceptance.py`: one-command numerical acceptance and
  batch-vs-serial throughput benchmark.

## Quick Start

```python
import torch

from padding_alignment import (
    AlignedDecoderModel,
    decode_step,
    forward_batch,
    single_sequence_forward,
)

prompts = [
    [12],
    [3, 7, 11, 19, 23],
    list(range(1, 513)),
]

model = AlignedDecoderModel(
    vocab_size=64,
    d_model=96,
    num_layers=3,
    num_heads=4,
    d_ff=256,
    max_position=1024,
    pad_token_id=0,
).eval()

with torch.no_grad():
    batch = forward_batch(
        model,
        prompts,
        padding_side="left",
        use_cache=True,
        return_rope=True,
    )

    reference = single_sequence_forward(model, prompts[0])
    short_length = len(prompts[0])
    short_start = int(batch.plan.offsets[0])
    max_error = (
        batch.hidden_states[0, short_start : short_start + short_length]
        - reference.hidden_states[0]
    ).abs().max()

    next_tokens = batch.next_token_ids
    decode = decode_step(model, batch, next_tokens)

print("max error:", float(max_error))
print("next tokens:", decode.next_token_ids.tolist())
```

For an existing padded tensor, recover the correct alignment without trusting
its old position IDs:

```python
from padding_alignment import plan_from_padded_batch

plan = plan_from_padded_batch(input_ids, attention_mask, pad_token_id=0)
```

## Validation

Install PyTorch and pytest in the target inference environment, then run:

```bash
python -m pytest -q
python scripts/verify_acceptance.py
```

The acceptance script uses float64 for the strict `1e-6` comparison across
final hidden states, every decoder layer's hidden states, RoPE query/key
vectors and logits. It then runs a float32 prefill benchmark comparing the
aligned batch path against a per-sequence serial loop and reports tokens/s and
speedup.

Useful benchmark options:

```bash
python scripts/verify_acceptance.py --batch-size 12 --iters 30 --min-speedup 2
python scripts/verify_acceptance.py --skip-benchmark --atol 1e-6
```

The default random batch always contains a one-token prompt and a 512-token
prompt, with remaining lengths sampled uniformly from `1..512`.
