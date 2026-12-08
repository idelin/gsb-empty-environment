# Chunked InfoNCE for multi-replica schedulers

`chunked_infonce.py` is a CPU-PyTorch + standard-library module that computes
the **global** InfoNCE objective over arbitrarily sharded replica embeddings
without materializing the global `N x N` similarity matrix.

## Why chunked

The block grid walks `query_block x key_block` pairs. Blocks are replica
shards (or `chunk_size` sub-blocks), so the largest live similarity block is
`O(local_shard^2)`. The forward keeps only per-anchor online log-sum-exp
statistics (`O(N)`); the custom autograd Function recomputes blocks in
backward and never retains all block logits. Gradients are routed to the
owning shard slots and land in each leaf's `.grad`, exactly like a dense
single-batch baseline.

Global ordinals are derived from the passed shard order, so uneven splits,
size-1 replicas, zero-row empty replicas and permuted arrangements never
shift the self-diagonal or source mask.

## One-directional InfoNCE

```python
import torch
from chunked_infonce import ChunkedInfoNCE, LogitScale, FalseNegativeMask

# Each replica owns a [m_r, D] leaf tensor; empty shards are allowed.
query_shards = [q_r0, q_r1, q_r2]
key_shards   = [k_r0, k_r1, k_r2]   # aligned ordinal i <-> positive i

scale = LogitScale(init_scale=1.0 / 0.07)   # learnable exp(log_scale)
criterion = ChunkedInfoNCE(scale, chunk_size=None, eps=1e-12)

loss = criterion(query_shards, key_shards)          # global mean InfoNCE
loss.backward()

scale.log_scale.grad          # exact temperature gradient
q_r0.grad                     # gradient for replica 0's raw embeddings
```

## Same-source false-negative masking + self diagonal

```python
mask = FalseNegativeMask(
    query_source=q_source_ids,   # length = total query rows, global ordinal order
    key_source=k_source_ids,     # shared source vocabulary with query
    self_diagonal=True,          # exclude (g, g) in a self-pool comparison
)
# targets[a] = global key ordinal of the designated positive for anchor a.
# The engine always re-allows the positive column, so it is never masked.
loss = ChunkedInfoNCE(scale)(pool_shards, mask=mask, targets=positive_index)
```

`mask` also accepts a block callable `fn(q_rows, k_rows) -> bool Tensor` or a
prebuilt global boolean tensor (indexed block-wise).

## Symmetric bidirectional contrastive

```python
from chunked_infonce import SymmetricContrastive

sym = SymmetricContrastive(scale, chunk_size=256)
loss = sym(image_shards, text_shards, mask=fn_mask)   # 0.5*(i2t + t2i)
loss.backward()
```

The reverse direction swaps the mask's source sides automatically; both
directions share one `LogitScale`.

## RemoteGrad routing across processes

In one process, pass `RemoteGrad` handles wherever shard tensors are accepted;
`loss.backward()` populates `handle.tensor.grad`.

For real multi-process execution (autograd cannot cross processes), compute
explicit normalized-space gradient payloads and ship them to each replica:

```python
from chunked_infonce import RemoteGrad, chunked_infonce_remote_routes

remotes_q = [RemoteGrad(q_r, replica_id=rid, offset=off, source_ids=src)
             for rid, (q_r, off, src) in enumerate(replica_specs_q)]
loss_value, scale_grad, routes = chunked_infonce_remote_routes(
    remotes_q, remotes_k, logit_scale=scale, mask=mask, chunk_size=256,
)
for route in routes:                 # route.grad is dL/d(normalized shard)
    ship_to_replica(route.replica_id, route.grad)
# On the owning replica, backprop through its local F.normalize then encoder.
```

The receiving side can also accumulate payloads with `RemoteGrad.receive`.

## Verification

```bash
pip install -e ".[test]"     # or: pip install torch pytest
PYTHONPATH=. pytest -q tests/test_chunked_infonce.py
node tools/validate_chunked.mjs   # dependency-free Float64 math/routing model
```

The pytest suite compares scalar loss, `LogitScale` gradient and every
shard gradient against an independent dense `F.cross_entropy` baseline in
float64 across uneven/empty/single/permutated partitions, masks, chunk sizes
and extreme scales, and asserts the block-memory bound.

## Import names

The canonical module is `chunked_infonce.py`. Root aliases re-export the same
API for scheduler conventions: `info_nce`, `infonce`, `chunked_info_nce`,
`solution`, `loss`, and the `w09_99a692091c` package.
