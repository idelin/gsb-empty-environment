# Hybrid-Sharded Sparse EmbeddingBag

CPU-only PyTorch implementation of a hybrid row/column sharded
`EmbeddingBag` aggregation layer for very large recommendation and retrieval
vocabularies.

## Import

```python
from hybrid_sparse_embedding import HybridShardedEmbeddingBag
```

Compatibility modules are also available:

```python
from hybrid_embedding_bag import HybridShardedEmbeddingBag
from hybrid_sharded_embedding import ShardedEmbeddingBag
from sharded_embedding import HybridShardedEmbeddingBag
```

## Design

The global table `(num_embeddings, embedding_dim)` is never allocated.  It is
partitioned into a grid of independent parameters:

```text
tables[row_block][column_block]  ->  (row_size, column_size)
```

For each bag:

1. Padding indices are removed before lookup.
2. Every token is routed to exactly one row block.
3. Each column block is reduced with PyTorch's native CPU
   `F.embedding_bag` kernel.
4. Row-block partials are combined.  Sums add, means divide by the number of
   non-padding tokens, and maxima keep full-table tie semantics.

Empty and all-padding bags return zero vectors for `sum`, `mean`, and `max`.
Duplicate indices are accumulated by the native kernels, including in sparse
backward.  The forward path has no mutable shared state and is safe for
concurrent calls.

## Usage

```python
import torch

from hybrid_sparse_embedding import HybridShardedEmbeddingBag

vocab, dim = 1_000_000, 128
layer = HybridShardedEmbeddingBag(
    vocab,
    dim,
    row_shards=16,
    col_shards=4,
    mode="mean",
    padding_idx=0,
    sparse=True,
    max_tie_policy="torch",
)

# 2D padded bags
tokens = torch.tensor([[3, 7, 0, 0], [5, 5, 9, 1]])
out = layer(tokens)                 # (2, 128)

# Packed variable-length bags with CSR end offsets
tokens = torch.tensor([3, 7, 5, 5, 9, 1])
offsets = torch.tensor([0, 2, 6])
weights = torch.tensor([1.0, -0.5, 1.0, 1.0, 0.25, 1.0])
out = layer(tokens, offsets=offsets, include_last_offset=True)
out = layer(
    tokens,
    offsets=offsets,
    per_sample_weights=weights,
    include_last_offset=True,
)
```

Explicit non-uniform partitions are supported:

```python
layer = HybridShardedEmbeddingBag(
    10_000,
    512,
    row_shards=[4096, 4096, 1808],
    col_shards=[128, 256, 128],
)
```

## Semantics

- `padding_idx` is excluded from both output and gradient; all-padding bags
  produce zeros.
- `mean` divides by the number of non-padding tokens in each bag.
- `sum` and `mean` support per-sample weights, including negative weights.
- `sparse=True` produces sparse COO gradients for each shard for `sum` and
  `mean`.  Native PyTorch does not support sparse max gradients, so max uses
  dense shard-block gradients.
- `max_tie_policy="torch"` is the default and reproduces PyTorch
  `embedding_bag` max selection, including duplicate indices and ties that
  span row shards.  Alternatives are `"first"`, `"all"`, and `"average"`.
- `include_last_offset=True` uses CSR end offsets of length
  `num_bags + 1`; `False` uses start offsets of length `num_bags`.  The
  `None` default auto-detects CSR offsets ending at the input length.

## Memory and throughput

The largest parameter block is bounded by
`ceil(num_embeddings / row_shards) * ceil(embedding_dim / col_shards)`.
Sum and mean lookups call the native CPU embedding-bag kernel once per
row-block/column-block pair, so batch work stays in tensor kernels rather than
Python per-index loops.

## Tests

```bash
pytest -q
```

