# VocabParallel Loss

`vocab_parallel_loss` is an importable CPU PyTorch component for a very large
output vocabulary split into 2–8 non-uniform `VocabParallel` shards. It fuses
the sharded LM-head projection, label-smoothed cross entropy, IgnoreIndex
masking, and the PaLM-style squared log-partition Z-Loss.

## Installation

```bash
python -m pip install -e .
```

The package only requires PyTorch. The test extras include pytest:

```bash
python -m pip install -e '.[test]'
python -m pytest -q
```

## Basic usage

Each weight shard has shape `[vocab_shard_width, hidden_size]`. Targets contain
global vocabulary ids and may contain `ignore_index` (default `-100`).

```python
import torch
from vocab_parallel_loss import VocabParallelLoss, split_vocab_sizes

vocab_size = 320_000
hidden_size = 4096
num_shards = 8
num_tokens = 128

sizes = split_vocab_sizes(vocab_size, num_shards)  # non-uniform remainder-safe split

hidden = torch.randn(num_tokens, hidden_size, dtype=torch.float32, requires_grad=True)
shard_weights = [
    torch.nn.Parameter(torch.randn(width, hidden_size, dtype=torch.float32) * 0.02)
    for width in sizes
]
targets = torch.randint(0, vocab_size, (num_tokens,), dtype=torch.long)
targets[torch.rand(num_tokens) < 0.1] = -100

loss_fn = VocabParallelLoss(
    shard_weights,
    ignore_index=-100,
    label_smoothing=0.1,
    z_loss_weight=1e-4,
    reduction="mean",
)
loss = loss_fn(hidden, targets)
loss.backward()

print(loss)
print(hidden.grad.shape)
for weight in shard_weights:
    print(weight.shape, torch.isfinite(weight.grad).all().item())
```

The functional API is equivalent:

```python
from vocab_parallel_loss import vocab_parallel_loss

loss = vocab_parallel_loss(
    hidden,
    shard_weights,
    targets,
    ignore_index=-100,
    label_smoothing=0.1,
    z_loss_weight=1e-4,
)
loss.backward()
```

If a shard stores its weight as `[hidden_size, vocab_shard_width]`, pass
`weight_layout="vocab_columns"`; the component transposes that local shard only.

## Multi-microbatch accumulation

For exact equivalence to concatenating all microbatches and normalizing by the
total number of active target tokens:

```python
from vocab_parallel_loss import accumulate_microbatches

microbatches = [(hidden_micro_0, targets_micro_0), (hidden_micro_1, targets_micro_1)]
total_loss = accumulate_microbatches(
    microbatches,
    shard_weights,
    ignore_index=-100,
    label_smoothing=0.1,
    z_loss_weight=1e-4,
)
```

Each microbatch uses `reduction="sum"` internally and is scaled by
`1 / total_active_tokens` before backward, so repeated `.backward()` calls
accumulate the same gradients as one unsharded global reference.

For ordinary fixed-step accumulation with equal effective normalization, use
`VocabParallelLossAccumulator(loss_fn, accumulation_steps=K)` and call
`add(hidden, targets)` for each microbatch.

## Numerical and memory design

- Global normalization uses a two-level stable log-sum-exp: per-shard maxima
  and shifted partitions are reduced over at most eight tiny shard statistics.
- Every shard is projected and processed independently. The implementation never
  concatenates shard logits or creates a full-vocabulary probability/log-probability
  tensor.
- Shifted exponentials use the global row maximum, so extreme absolute logit
  magnitudes do not create `exp(±large)` overflow.
- Loss reductions and label-smoothing uniform terms use float64 accumulation
  where beneficial; gradients are returned in the input tensor dtype.
- All-ignored microbatches produce a zero scalar and zero gradients for the
  hidden state and every shard weight.
- Empty target shards are handled by sparse per-shard target rows; shard widths
  need not divide the vocabulary evenly.
- The custom autograd path recomputes one local shard during backward and
  immediately forms that shard's hidden/weight VJPs, keeping transient tensors
  bounded by the local shard width.

The loss convention matches PyTorch's label-smoothed cross entropy:

```text
L_CE = mean_valid[-(1 - eps) log p_y - eps * mean_v log p_v]
L_Z  = z_loss_weight * mean_valid[(log sum_v exp(logit_v))^2]
```

## Verification

Run the PyTorch reference comparison suite:

```bash
python -m pytest -q
```

Run the standalone correctness and 1.5x timing gate:

```bash
python scripts/benchmark_vocab_parallel_loss.py \
  --vocab-size 32768 --num-shards 8 --tokens 32 --hidden-size 256
```

A larger production-shape timing check can use `--vocab-size 320000`; the
script compares against a materialized full-vocabulary reference and fails if
the sharded end-to-end ratio exceeds `1.5`.

In an environment without PyTorch, `scripts/numpy_math_check.py` uses a small
NumPy tensor shim to exercise the same streaming helper math across 2–8 shards,
non-uniform sizes, ignored/empty/all-ignore cases, and extreme magnitudes.
