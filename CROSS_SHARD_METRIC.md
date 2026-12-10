# Cross-shard metric learning component

`cross_shard_metric.py` is a dependency-light, importable PyTorch component for
global HardNegative/SemiHard mining and stable TripletMargin-style losses over
2–8 uneven CPU shards.

## Usage

```python
import torch
from cross_shard_metric import CrossShardTripletLoss

shard_embeddings = [
    torch.randn(128, 256, requires_grad=True),
    torch.randn(64, 256, requires_grad=True),
    torch.randn(256, 256, requires_grad=True),
]
shard_labels = [
    torch.randint(0, 32, (128,)),
    torch.randint(0, 32, (64,)),
    torch.randint(0, 32, (256,)),
]

criterion = CrossShardTripletLoss(
    margin=1.0,
    metric="euclidean",          # or "cosine"
    mining="hard",               # "hard", "semi", or "both"
    chunk_size=1024,             # distance block edge; block <= chunk_size**2 entries
    # memory_limit_bytes=4 * 1024**2,
    reduction="mean",
)

loss, mined = criterion(
    shard_embeddings,
    shard_labels,
    return_mining=True,
)
loss.backward()

global_grad = torch.cat([shard.grad for shard in shard_embeddings], dim=0)
print(mined.triplet_count, mined.stats["peak_block_elements"])
```

A single concatenated tensor can also be cut explicitly:

```python
loss = CrossShardTripletLoss(...)(
    embeddings,
    labels,
    shard_sizes=(128, 64, 256),
)
```

For shuffled shards whose rows must be aligned to an external global order,
pass per-shard `global_indices` (or one concatenated index tensor). The miner
sorts by those stable IDs before canonical tie resolution.

## Mining semantics

- `hard`: for every anchor with a same-label peer and a different-label sample,
  choose the farthest same-label positive and the nearest different-label
  negative.
- `semi`: choose the nearest negative satisfying
  `d_positive < d_negative < d_positive + semi_margin`; `semi_margin` defaults
  to `margin`. `semi_fallback="hard"` (default) uses the global hardest
  negative when no semi-hard candidate exists; `"skip"` omits the anchor.
- `both`: emits deterministic hard and semi triplets.

Equal distances are resolved by the smallest global row index. Block reductions
process global columns in ascending order and use strict improvements, so the
selected pairs match first-occurrence `argmax`/`argmin` on a global matrix for
the same concatenated/global-ID order.

Isolated single-sample classes have no valid positive and are omitted as
anchors, but their rows remain available as negative candidates and can receive
gradients through that role. Batches with no legal triplet return a connected
zero loss and zero gradients.

## Numerical and memory guarantees

- Selected indices are mined under `torch.no_grad()` from detached block
  distances. The differentiable loss then gathers only selected rows and uses
  stable aligned distances.
- Euclidean selected distance is `sqrt(sum((x-y)^2) + eps)`, avoiding NaN
  backward at exact coincidence. Cosine distance uses PyTorch cosine
  similarity convention with an epsilon floor.
- No `N x N` distance tensor is allocated by the production path. Every
  distance evaluation is an `[block_rows, block_cols]` block planned by
  `ChunkQuota`; `MiningResult.stats["peak_block_elements"]` and
  `peak_block_bytes` report the observed maximum.
- The straightforward full-matrix oracle is
  `global_reference_triplet_loss(...)`; it is intended for tests and benchmarks,
  not production sharded execution.

## Gradient accumulation

`MicroBatchAccumulator` divides each micro-batch loss by
`accumulation_steps`, calls backward, and steps/zeroes the optimizer after the
last micro-batch.

## Validation

```bash
python -m pytest -q
python tests/test_cross_shard_metric.py
python benchmark_cross_shard.py --n 8192 --d 128 --classes 2048 --shards 8
```

The test suite compares 2–8 uneven cuts, row permutations, isolated classes,
empty triplet batches, exact distance ties, coincident features, Euclidean and
cosine metrics, hard/semi/both mining, finite gradients, and block quotas. The
benchmark checks the `3e-6` loss/gradient tolerance against the full-matrix
oracle and enforces the median sharded/global step ratio to be at most `1.6`.
