"""Cross-shard hash-bucket self-attention for CPU tensors.

The module in this file is deliberately framework-light: it only depends on
PyTorch and works with CPU tensors (CUDA also works if the caller moves both
the module and the inputs there).  It implements two mathematically
equivalent paths:

* :func:`central_bucket_attention` -- the single-replica reference path.
* :func:`cross_shard_bucket_attention` -- a simulated multi-shard path which
  reconstructs the global per-bucket key/value sets before the local block
  attention is evaluated.

A bucket is a set of token positions selected by a stable integer bucket id.
Queries in a bucket attend to every key in *that* bucket, regardless of which
simulated shard owns the key.  This is exactly the "bucket boundary is shared
by all shards" semantics.  Empty buckets, and rows whose bucket has no
unmasked keys, produce zeros instead of NaNs.

Canonical tensor layout
----------------------

Internally the code uses ``[batch, heads, sequence, head_dim]``.  Public
functions accept the following common layouts and restore the input layout:

``[N, D]``
    A single head, unbatched.
``[N, H, D]``
    Sequence-first, unbatched.
``[B, H, N, D]``
    Standard attention layout (default for four-dimensional inputs).
``[B, N, H, D]``
    Batch-first / token-major layout.
``[N, B, H, D]``
    Sequence-first batched layout.

The ``layout`` keyword may be used to disambiguate a four-dimensional tensor
whose second and third dimensions happen to be equal.

Bucket-id convention
--------------------

Bucket ids are non-negative integers.  A negative bucket id is treated as a
padding/empty-row marker: such queries produce zero output and such keys are
never attended to.  Bucket ids may be shared by every head (``[N]`` or
``[B, N]``) or supplied per head (``[B, H, N]``).

Mask convention
---------------

``key_padding_mask`` and ``query_padding_mask`` use the usual boolean
convention: ``True`` means "ignore this position".  ``attention_mask`` may be
a boolean mask where ``True`` means "allow the key" or a floating-point
additive mask (``0`` means allow, large negative values mean mask).
"""

from __future__ import annotations

import math
from typing import Any, Callable, Optional, Sequence, Tuple, Union

import torch
import torch.nn.functional as F
from torch import Tensor, nn

ALIGNMENT_TOLERANCE = 1e-6
TOLERANCE = ALIGNMENT_TOLERANCE

__all__ = [
    "ALIGNMENT_TOLERANCE",
    "TOLERANCE",
    "align_bucket_attention",
    "align_sharded_attention",
    "assign_bucket_ids",
    "assert_bucket_alignment",
    "bucket_attention",
    "bucket_attention_alignment",
    "bucket_attention_forward",
    "bucket_attention_reference",
    "bucketized_attention",
    "bucket_ids_from_input_ids",
    "central_bucket_attention",
    "centralized_bucket_attention",
    "compute_bucket_ids",
    "cross_shard_align_bucket_attention",
    "cross_shard_attention",
    "cross_shard_bucket_attention",
    "cross_shard_bucket_attention_alignment",
    "full_bucket_attention",
    "hash_bucket_ids",
    "hash_buckets",
    "max_abs_error",
    "reference_bucket_attention",
    "sharded_attention",
    "sharded_bucket_attention",
    "stable_hash_bucket_ids",
    "verify_bucket_alignment",
    "BucketAttention",
    "BucketAttentionLayer",
    "BucketAttentionModule",
    "BucketedAttention",
    "BucketizedSelfAttention",
    "CentralBucketAttention",
    "CrossShardBucketAttention",
    "CrossShardBucketAttentionLayer",
    "CrossShardLocalAttention",
    "HashBucketAttention",
    "HashBucketSelfAttention",
    "MultiShardBucketAttention",
    "ReferenceBucketAttention",
    "ShardedHashBucketAttention",
    "ShardedBucketAttention",
    "ShardedBucketAttentionLayer",
]


# ---------------------------------------------------------------------------
# Hashing / bucket assignment
# ---------------------------------------------------------------------------


def _mix_32(x: Tensor) -> Tensor:
    """A deterministic 32-bit integer mixer.

    PyTorch's integer arithmetic wraps in two's complement.  Masking to 32
    bits after every multiply keeps the mixer deterministic and independent of
    the host Python process (unlike :func:`hash`).
    """

    x = x.to(torch.int64) & 0xFFFFFFFF
    x = x ^ (x >> 16)
    x = (x * 0x7FEB352D) & 0xFFFFFFFF
    x = x ^ (x >> 15)
    x = (x * 0x45D9F3B) & 0xFFFFFFFF
    x = x ^ (x >> 16)
    return x


def hash_bucket_ids(
    input_ids: Tensor,
    num_buckets: int,
    *,
    salt: int = 0,
    seed: Optional[int] = None,
) -> Tensor:
    """Map integer token ids to stable bucket ids in ``[0, num_buckets)``.

    The mapping is a pure function of the token id and ``salt``.  Therefore a
    token receives the same bucket on every shard and in every process.
    """

    if seed is not None:
        salt = int(seed)
    if num_buckets <= 0:
        raise ValueError("num_buckets must be a positive integer")
    ids = torch.as_tensor(input_ids)
    if not ids.is_floating_point():
        ids = ids.to(torch.int64)
    else:
        raise TypeError("input_ids must contain integer token ids")
    mixed = _mix_32(ids + int(salt))
    return torch.remainder(mixed, int(num_buckets)).to(torch.long)


# Friendly aliases.
compute_bucket_ids = hash_bucket_ids
assign_bucket_ids = hash_bucket_ids
bucket_ids_from_input_ids = hash_bucket_ids
hash_buckets = hash_bucket_ids
stable_hash_bucket_ids = hash_bucket_ids


# ---------------------------------------------------------------------------
# Layout and mask normalization
# ---------------------------------------------------------------------------

_FOUR_D_LAYOUTS = ("bhnd", "bnhd", "nbhd", "nhbd")


def _bucket_seq_len(bucket_ids: Any) -> Optional[int]:
    if bucket_ids is None:
        return None
    if isinstance(bucket_ids, (list, tuple)):
        if not bucket_ids:
            return None
        first = torch.as_tensor(bucket_ids[0])
        if first.ndim == 0:
            # A plain Python sequence of bucket ids, not a list of shards.
            return len(bucket_ids)
        total = 0
        for part in bucket_ids:
            part_t = torch.as_tensor(part)
            if part_t.ndim == 0:
                raise ValueError("bucket_ids entries must have a sequence dimension")
            total += int(part_t.shape[-1])
        return total
    t = torch.as_tensor(bucket_ids)
    return None if t.ndim == 0 else int(t.shape[-1])


def _infer_layout(
    tensor: Tensor,
    *,
    layout: Optional[str],
    seq_len: Optional[int],
    num_heads: Optional[int],
) -> str:
    if layout is not None:
        layout = (
            layout.lower()
            .replace("_", "")
            .replace("-", "")
            .replace(",", "")
            .replace(" ", "")
        )
        if layout in ("nd", "n,d"):
            return "nd"
        if layout in ("nhd", "nh,d", "shd"):
            return "nhd"
        if layout in ("bnd", "bsd", "bnd,", "bd"):
            return "bnd"
        if layout in _FOUR_D_LAYOUTS or layout in ("bhsd",):
            return "bhnd" if layout == "bhsd" else layout
        if layout == "bshd":
            return "bnhd"
        if layout == "sbhd":
            return "nbhd"
        if layout == "shbd":
            return "nhbd"
        raise ValueError(
            "layout must be one of 'nd', 'nhd', 'bhnd', 'bnhd', 'nbhd', 'nhbd'"
        )

    if tensor.ndim == 2:
        return "nd"
    if tensor.ndim == 3:
        if (
            seq_len is not None
            and tensor.shape[0] != seq_len
            and tensor.shape[1] == seq_len
        ):
            return "bnd"
        return "nhd"
    if tensor.ndim != 4:
        raise ValueError("q, k and v must have 2, 3 or 4 dimensions")

    candidates: list[str] = []
    if seq_len is not None:
        if tensor.shape[2] == seq_len:
            candidates.append("bhnd")
        if tensor.shape[1] == seq_len:
            candidates.append("bnhd")
        if tensor.shape[0] == seq_len:
            candidates.append("nbhd")
    if candidates:
        # Standard attention layout wins ties.
        return candidates[0]
    if num_heads is not None:
        if tensor.shape[1] == num_heads:
            return "bhnd"
        if tensor.shape[2] == num_heads:
            return "bnhd"
    return "bhnd"


def _to_bhnd(tensor: Tensor, layout: str) -> Tensor:
    if layout == "nd":
        return tensor.unsqueeze(0).unsqueeze(0)
    if layout == "bnd":
        return tensor.unsqueeze(1)
    if layout == "nhd":
        return tensor.unsqueeze(0)
    if layout == "bhnd":
        return tensor
    if layout == "bnhd":
        return tensor.permute(0, 2, 1, 3)
    if layout == "nbhd":
        return tensor.permute(1, 2, 0, 3)
    if layout == "nhbd":
        return tensor.permute(2, 1, 0, 3)
    raise ValueError(f"unknown layout {layout!r}")


def _from_bhnd(tensor: Tensor, layout: str) -> Tensor:
    if layout == "nd":
        return tensor[0, 0]
    if layout == "bnd":
        return tensor.squeeze(1)
    if layout == "nhd":
        return tensor[0]
    if layout == "bhnd":
        return tensor
    if layout == "bnhd":
        return tensor.permute(0, 2, 1, 3)
    if layout == "nbhd":
        return tensor.permute(2, 0, 1, 3)
    if layout == "nhbd":
        return tensor.permute(2, 1, 0, 3)
    raise ValueError(f"unknown layout {layout!r}")


def _normalize_bucket_ids(
    bucket_ids: Any,
    *,
    batch: int,
    heads: int,
    seq: int,
    device: torch.device,
) -> Optional[Tensor]:
    if bucket_ids is None:
        return None

    if isinstance(bucket_ids, (list, tuple)):
        if not bucket_ids:
            return None
        first = torch.as_tensor(bucket_ids[0])
        if first.ndim == 0:
            ids = torch.as_tensor(bucket_ids, device=device).to(torch.long)
        else:
            parts = [
                torch.as_tensor(part, device=device).to(torch.long)
                for part in bucket_ids
            ]
            ids = torch.cat(parts, dim=-1)
    else:
        ids = torch.as_tensor(bucket_ids, device=device).to(torch.long)

    if ids.ndim == 0:
        return ids.reshape(1, 1, 1).expand(batch, heads, seq)
    if ids.ndim == 1:
        if ids.shape[0] != seq:
            raise ValueError(
                f"bucket_ids has length {ids.shape[0]}, expected {seq}"
            )
        return ids.reshape(1, 1, seq).expand(batch, heads, seq)
    if ids.ndim == 2:
        if ids.shape == (batch, seq):
            return ids.unsqueeze(1).expand(batch, heads, seq)
        if ids.shape == (heads, seq) and batch == 1:
            return ids.unsqueeze(0)
        if ids.shape == (batch * heads, seq):
            return ids.reshape(batch, heads, seq)
        if ids.shape == (seq, heads) and batch == 1:
            return ids.permute(1, 0).unsqueeze(0)
        if ids.shape == (seq, batch):
            return ids.permute(1, 0).unsqueeze(1).expand(batch, heads, seq)
    if ids.ndim == 3:
        if ids.shape == (batch, heads, seq):
            return ids
        if ids.shape == (batch, 1, seq):
            return ids.expand(batch, heads, seq)
        if ids.shape == (heads, batch, seq):
            return ids.permute(1, 0, 2)
        if ids.shape == (batch, seq, heads):
            return ids.permute(0, 2, 1)
    if ids.ndim == 4 and ids.shape[-1] == 1:
        return _normalize_bucket_ids(
            ids.squeeze(-1),
            batch=batch,
            heads=heads,
            seq=seq,
            device=device,
        )
    raise ValueError(
        "bucket_ids must have shape [N], [B,N], [B*H,N], [B,H,N], or [H,N] "
        f"(got {tuple(ids.shape)})"
    )


def _normalize_padding_mask(
    mask: Any,
    *,
    batch: int,
    heads: int,
    seq: int,
    device: torch.device,
    name: str,
) -> Optional[Tensor]:
    if mask is None:
        return None
    if isinstance(mask, (list, tuple)):
        if not mask:
            return None
        first = torch.as_tensor(mask[0])
        if first.ndim == 0:
            m = torch.as_tensor(mask, device=device)
        else:
            m = torch.cat(
                [torch.as_tensor(part, device=device) for part in mask],
                dim=-1,
            )
    else:
        m = torch.as_tensor(mask, device=device)
    if m.ndim == 1:
        if m.shape[0] != seq:
            raise ValueError(f"{name} has length {m.shape[0]}, expected {seq}")
        m = m.reshape(1, 1, seq).expand(batch, heads, seq)
    elif m.ndim == 2:
        if m.shape == (batch, seq):
            m = m.unsqueeze(1).expand(batch, heads, seq)
        elif m.shape == (heads, seq) and batch == 1:
            m = m.unsqueeze(0)
        elif m.shape == (batch * heads, seq):
            m = m.reshape(batch, heads, seq)
        elif m.shape == (seq, heads) and batch == 1:
            m = m.permute(1, 0).unsqueeze(0)
        elif m.shape == (seq, batch):
            m = m.permute(1, 0).unsqueeze(1).expand(batch, heads, seq)
        else:
            raise ValueError(f"invalid shape for {name}: {tuple(m.shape)}")
    elif m.ndim == 3:
        if m.shape == (batch, heads, seq):
            pass
        elif m.shape == (batch, 1, seq):
            m = m.expand(batch, heads, seq)
        elif m.shape == (heads, batch, seq):
            m = m.permute(1, 0, 2)
        elif m.shape == (batch, seq, heads):
            m = m.permute(0, 2, 1)
        else:
            raise ValueError(f"invalid shape for {name}: {tuple(m.shape)}")
    else:
        raise ValueError(f"invalid shape for {name}: {tuple(m.shape)}")

    if m.dtype != torch.bool:
        if m.is_floating_point():
            # Accept 1.0/0.0 masks as a convenience.
            m = m != 0
        else:
            m = m.to(torch.bool)
    return m


def _normalize_attention_mask(
    mask: Any,
    *,
    batch: int,
    heads: int,
    seq: int,
    device: torch.device,
) -> Optional[Tensor]:
    if mask is None:
        return None
    m = torch.as_tensor(mask, device=device)
    if m.ndim == 2:
        if m.shape != (seq, seq):
            raise ValueError(
                f"attention_mask has shape {tuple(m.shape)}, expected ({seq}, {seq})"
            )
        m = m.reshape(1, 1, seq, seq).expand(batch, heads, seq, seq)
    elif m.ndim == 3:
        if m.shape == (batch, seq, seq):
            m = m.unsqueeze(1).expand(batch, heads, seq, seq)
        elif m.shape == (heads, seq, seq) and batch == 1:
            m = m.unsqueeze(0)
        else:
            raise ValueError(f"invalid attention_mask shape: {tuple(m.shape)}")
    elif m.ndim == 4:
        if m.shape == (batch, heads, seq, seq):
            pass
        elif m.shape == (batch, 1, seq, seq):
            m = m.expand(batch, heads, seq, seq)
        elif m.shape == (batch, seq, heads, seq):
            m = m.permute(0, 2, 1, 3)
        else:
            raise ValueError(f"invalid attention_mask shape: {tuple(m.shape)}")
    else:
        raise ValueError(f"invalid attention_mask shape: {tuple(m.shape)}")
    return m


# ---------------------------------------------------------------------------
# Core bucket-local attention
# ---------------------------------------------------------------------------


def _attend_block(
    q_block: Tensor,
    k_block: Tensor,
    v_block: Tensor,
    *,
    scale: Optional[float],
    key_padding: Optional[Tensor],
    query_positions: Tensor,
    key_positions: Tensor,
    causal: bool,
    attn_mask: Optional[Tensor],
) -> Tuple[Tensor, Tensor]:
    """Evaluate one bucket block.

    ``q_block`` / ``k_block`` / ``v_block`` have shape
    ``[heads, block_len, head_dim]`` (or ``[block_len, head_dim]`` for the
    per-head path).  The returned shapes are ``[heads, nq, d]`` and
    ``[heads, nq, nk]`` respectively.
    """

    if k_block.shape[-2] == 0:
        out = q_block.new_zeros(
            (*q_block.shape[:-1], v_block.shape[-1])
        )
        weights = q_block.new_zeros(
            (*q_block.shape[:-1], 0)
        )
        return out, weights

    scores = torch.matmul(q_block, k_block.transpose(-1, -2))
    if scale is not None:
        scores = scores * scale

    keep = torch.ones(
        scores.shape, dtype=torch.bool, device=scores.device
    )
    if causal:
        # Positions are global sequence positions, not per-shard positions.
        keep = keep & (
            key_positions.reshape(*([1] * (scores.ndim - 2)), -1)
            <= query_positions.reshape(*([1] * (scores.ndim - 2)), -1, 1)
        )
    if key_padding is not None:
        keep = keep & (
            ~key_padding
        ).reshape(
            *key_padding.shape[:-1], 1, key_padding.shape[-1]
        )

    additive: Optional[Tensor] = None
    if attn_mask is not None:
        if attn_mask.dtype == torch.bool or not attn_mask.is_floating_point():
            keep = keep & attn_mask.to(torch.bool)
        else:
            additive = attn_mask.to(dtype=scores.dtype)

    if additive is not None:
        scores = scores + additive

    # A non-finite score (for example from an additive -inf mask) cannot
    # contribute.  Fold that into the keep mask so an all-masked row is
    # detected and safely zeroed.
    keep = keep & torch.isfinite(scores)
    valid = keep.any(dim=-1)
    neg_inf = torch.finfo(scores.dtype).min
    masked_scores = scores.masked_fill(~keep, neg_inf)
    safe_scores = torch.where(
        valid.unsqueeze(-1),
        masked_scores,
        torch.zeros_like(masked_scores),
    )
    weights = torch.softmax(safe_scores, dim=-1)
    weights = weights * valid.unsqueeze(-1).to(dtype=weights.dtype)
    out = torch.matmul(weights, v_block)
    return out, weights


def _positions_for_bucket(bucket_ids: Tensor, bucket: int) -> Tensor:
    return torch.nonzero(bucket_ids == bucket, as_tuple=False).reshape(-1)


def _bucket_attention_core(
    q: Tensor,
    k: Tensor,
    v: Tensor,
    bucket_ids: Optional[Tensor],
    key_bucket_ids: Optional[Tensor] = None,
    *,
    scale: Optional[float],
    causal: bool,
    key_padding_mask: Optional[Tensor],
    query_padding_mask: Optional[Tensor],
    attention_mask: Optional[Tensor],
    return_weights: bool,
) -> Tuple[Tensor, Optional[Tensor]]:
    """Canonical ``[B,H,N,D]`` bucket attention.

    This is the numerical reference used by both the centralized and the
    cross-shard entry points.  Keeping one core routine is intentional: it
    guarantees that changing the simulated shard layout cannot change the
    mathematical operation.
    """

    if q.ndim != 4:
        raise ValueError("internal q tensor must be [B,H,N,D]")
    batch, heads, seq, head_dim = q.shape
    if k.shape[:2] != q.shape[:2] or v.shape[:2] != q.shape[:2]:
        raise ValueError("q, k and v must agree on batch and head dimensions")
    if k.shape[-2] != seq:
        raise ValueError(
            "this self-attention host requires q and k to have the same sequence length"
        )
    if k.shape[-2] != v.shape[-2]:
        raise ValueError("k and v must have the same sequence length")

    if bucket_ids is None:
        # Without token ids there is no meaningful hash.  A position-based
        # partition is still deterministic and is useful for smoke tests.
        bucket_ids = (
            torch.arange(seq, device=q.device) % max(1, seq)
        ).reshape(1, 1, seq).expand(batch, heads, seq)

    bucket_ids = bucket_ids.to(device=q.device, dtype=torch.long)
    if bucket_ids.shape != (batch, heads, seq):
        raise ValueError(
            "bucket_ids must normalize to [B,H,N], got "
            f"{tuple(bucket_ids.shape)}"
        )
    if key_bucket_ids is None:
        key_bucket_ids = bucket_ids
    else:
        key_bucket_ids = key_bucket_ids.to(device=q.device, dtype=torch.long)
        if key_bucket_ids.shape != (batch, heads, k.shape[-2]):
            raise ValueError(
                "key_bucket_ids must normalize to [B,H,K], got "
                f"{tuple(key_bucket_ids.shape)}"
            )

    if scale is None:
        scale = 1.0 / math.sqrt(head_dim) if head_dim > 0 else 1.0

    out_parts: list[Tensor] = []
    weight_parts: list[Tensor] = []

    for b in range(batch):
        q_ids_b = bucket_ids[b]  # [H, N]
        k_ids_b = key_bucket_ids[b]  # [H, K]
        shared = bool((q_ids_b == q_ids_b[0:1]).all().item()) and bool(
            (k_ids_b == k_ids_b[0:1]).all().item()
        )

        if shared:
            q_ids_common = q_ids_b[0]
            k_ids_common = k_ids_b[0]
            out_b = q.new_zeros((heads, seq, v.shape[-1]))
            if return_weights:
                weights_b = q.new_zeros((heads, seq, seq))
            else:
                weights_b = None

            active = q_ids_common[q_ids_common >= 0]
            for bucket_t in torch.unique(active, sorted=True):
                bucket = int(bucket_t.item())
                q_pos = _positions_for_bucket(q_ids_common, bucket)
                k_pos = _positions_for_bucket(k_ids_common, bucket)

                q_block = q[b][:, q_pos, :]
                k_block = k[b][:, k_pos, :]
                v_block = v[b][:, k_pos, :]
                if key_padding_mask is not None:
                    kp = key_padding_mask[b][:, k_pos]
                else:
                    kp = None

                attn_block = None
                if attention_mask is not None:
                    attn_block = attention_mask[b][:, q_pos, :][:, :, k_pos]

                block_out, block_weights = _attend_block(
                    q_block,
                    k_block,
                    v_block,
                    scale=scale,
                    key_padding=kp,
                    query_positions=q_pos,
                    key_positions=k_pos,
                    causal=causal,
                    attn_mask=attn_block,
                )
                out_b = out_b.index_copy(1, q_pos, block_out)

                if return_weights:
                    scatter_block = q.new_zeros((heads, q_pos.numel(), seq))
                    scatter_block = scatter_block.index_copy(
                        2, k_pos, block_weights
                    )
                    weights_b = weights_b.index_copy(
                        1, q_pos, scatter_block
                    )

            out_parts.append(out_b)
            if return_weights:
                weight_parts.append(weights_b)
        else:
            # Bucket ids vary by head.  Process heads independently; the
            # blocks remain exact and the result is still shard invariant.
            out_heads: list[Tensor] = []
            weight_heads: list[Tensor] = []
            for h in range(heads):
                q_ids_h = q_ids_b[h]
                k_ids_h = k_ids_b[h]
                out_h = q.new_zeros((seq, v.shape[-1]))
                if return_weights:
                    weights_h = q.new_zeros((seq, seq))
                else:
                    weights_h = None

                active = q_ids_h[q_ids_h >= 0]
                for bucket_t in torch.unique(active, sorted=True):
                    bucket = int(bucket_t.item())
                    q_pos = _positions_for_bucket(q_ids_h, bucket)
                    k_pos = _positions_for_bucket(k_ids_h, bucket)

                    q_block = q[b, h, q_pos, :]
                    k_block = k[b, h, k_pos, :]
                    v_block = v[b, h, k_pos, :]
                    if key_padding_mask is not None:
                        kp = key_padding_mask[b, h, k_pos]
                    else:
                        kp = None
                    attn_block = None
                    if attention_mask is not None:
                        attn_block = attention_mask[b, h][q_pos, :][:, k_pos]

                    block_out, block_weights = _attend_block(
                        q_block,
                        k_block,
                        v_block,
                        scale=scale,
                        key_padding=kp,
                        query_positions=q_pos,
                        key_positions=k_pos,
                        causal=causal,
                        attn_mask=attn_block,
                    )
                    out_h = out_h.index_copy(0, q_pos, block_out)
                    if return_weights:
                        scatter_block = q.new_zeros((q_pos.numel(), seq))
                        scatter_block = scatter_block.index_copy(
                            1, k_pos, block_weights
                        )
                        weights_h = weights_h.index_copy(
                            0, q_pos, scatter_block
                        )

                out_heads.append(out_h)
                if return_weights:
                    weight_heads.append(weights_h)

            out_b = torch.stack(out_heads, dim=0)
            out_parts.append(out_b)
            if return_weights:
                weight_parts.append(torch.stack(weight_heads, dim=0))

    if out_parts:
        out = torch.stack(out_parts, dim=0)
    else:
        out = q.new_zeros((batch, heads, seq, v.shape[-1]))
    if return_weights:
        if weight_parts:
            weights_out = torch.stack(weight_parts, dim=0)
        else:
            weights_out = q.new_zeros((batch, heads, seq, seq))
    else:
        weights_out = None

    if query_padding_mask is not None:
        keep_q = (~query_padding_mask).unsqueeze(-1).to(dtype=out.dtype)
        out = out * keep_q
        if return_weights:
            weights_out = weights_out * keep_q

    # If every bucket was empty/padded there are no attention-block graph
    # nodes.  Keep the output connected to the inputs so backward still
    # produces well-defined (zero) gradients instead of a graph error.
    any_input_grad = bool(q.requires_grad or k.requires_grad or v.requires_grad)
    if any_input_grad and not out.requires_grad:
        out = out + (q.sum() + k.sum() + v.sum()) * 0.0
    if return_weights and any_input_grad and not weights_out.requires_grad:
        weights_out = weights_out + (q.sum() + k.sum()) * 0.0

    return out, weights_out


# ---------------------------------------------------------------------------
# Shard-size helpers and tensor-list reconstruction
# ---------------------------------------------------------------------------


def _equal_chunk_sizes(seq: int, parts: int) -> list[int]:
    if parts <= 0:
        raise ValueError("number of shards must be positive")
    if parts > seq:
        # Match the useful part of torch.tensor_split's behavior: the first
        # ``seq`` shards receive one token and the rest are empty.
        return [1] * seq + [0] * (parts - seq)
    base, remainder = divmod(seq, parts)
    return [base + (1 if i < remainder else 0) for i in range(parts)]


def _resolve_shard_sizes(
    seq: int,
    *,
    shard_sizes: Optional[Union[int, Sequence[int]]],
    num_shards: Optional[Union[int, Sequence[int]]],
) -> list[int]:
    if shard_sizes is not None:
        if isinstance(shard_sizes, int):
            sizes = _equal_chunk_sizes(seq, shard_sizes)
        else:
            sizes = [int(x) for x in shard_sizes]
    elif num_shards is None:
        return [seq]
    elif isinstance(num_shards, int):
        sizes = _equal_chunk_sizes(seq, num_shards)
    else:
        sizes = [int(x) for x in num_shards]

    if any(x < 0 for x in sizes):
        raise ValueError("shard sizes must be non-negative")
    if not sizes:
        sizes = [seq]
    if sum(sizes) != seq:
        raise ValueError(
            f"shard sizes sum to {sum(sizes)}, expected sequence length {seq}"
        )
    return sizes


def _is_shard_sequence(value: Any) -> bool:
    return isinstance(value, (list, tuple))


def _split_along_dim(tensor: Tensor, sizes: Sequence[int], dim: int) -> list[Tensor]:
    """Split with explicit (possibly zero) sizes using differentiable views."""

    parts: list[Tensor] = []
    start = 0
    for size in sizes:
        parts.append(tensor.narrow(dim, start, int(size)))
        start += int(size)
    return parts


def _cat_shards(
    value: Any,
    *,
    layout: Optional[str],
    seq_len: Optional[int],
    num_heads: Optional[int],
) -> Tuple[Tensor, list[int], str]:
    """Normalize a tensor or list of shard tensors to canonical ``[B,H,N,D]``."""

    if not _is_shard_sequence(value):
        tensor = torch.as_tensor(value)
        chosen_layout = _infer_layout(
            tensor, layout=layout, seq_len=seq_len, num_heads=num_heads
        )
        canonical = _to_bhnd(tensor, chosen_layout)
        return canonical, [int(canonical.shape[2])], chosen_layout

    parts = [torch.as_tensor(part) for part in value]
    if not parts:
        raise ValueError("shard tensor list must not be empty")
    chosen_layout = _infer_layout(
        parts[0], layout=layout, seq_len=None, num_heads=num_heads
    )
    canonical = [_to_bhnd(part, chosen_layout) for part in parts]
    batch, heads = canonical[0].shape[:2]
    for part in canonical[1:]:
        if part.shape[:2] != (batch, heads):
            raise ValueError("all shards must agree on batch and head dimensions")
    sizes = [int(part.shape[2]) for part in canonical]
    if seq_len is not None and sum(sizes) != seq_len:
        raise ValueError(
            f"shard sequence lengths sum to {sum(sizes)}, expected {seq_len}"
        )
    return torch.cat(canonical, dim=2), sizes, chosen_layout


def _prepare_inputs(
    q: Any,
    k: Any,
    v: Any,
    bucket_ids: Any,
    *,
    layout: Optional[str],
    num_heads: Optional[int],
) -> Tuple[Tensor, Tensor, Tensor, Optional[Tensor], list[int], str]:
    seq_hint = _bucket_seq_len(bucket_ids)
    q_cat, q_sizes, chosen_layout = _cat_shards(
        q,
        layout=layout,
        seq_len=seq_hint,
        num_heads=num_heads,
    )

    if _is_shard_sequence(k):
        k_cat, _, _ = _cat_shards(
            k,
            layout=chosen_layout,
            seq_len=None,
            num_heads=num_heads,
        )
    else:
        k_cat = _to_bhnd(
            torch.as_tensor(k),
            _infer_layout(
                torch.as_tensor(k),
                layout=chosen_layout,
                seq_len=int(q_cat.shape[2]),
                num_heads=num_heads,
            ),
        )
    if _is_shard_sequence(v):
        v_cat, _, _ = _cat_shards(
            v,
            layout=chosen_layout,
            seq_len=None,
            num_heads=num_heads,
        )
    else:
        v_cat = _to_bhnd(
            torch.as_tensor(v),
            _infer_layout(
                torch.as_tensor(v),
                layout=chosen_layout,
                seq_len=int(q_cat.shape[2]),
                num_heads=num_heads,
            ),
        )

    batch, heads, seq, _ = q_cat.shape
    if k_cat.shape != q_cat.shape:
        raise ValueError(
            f"q and k must have the same shape after shard gathering: "
            f"{tuple(q_cat.shape)} vs {tuple(k_cat.shape)}"
        )
    if v_cat.shape[:3] != q_cat.shape[:3]:
        raise ValueError(
            f"q and v must agree on batch/head/sequence: "
            f"{tuple(q_cat.shape)} vs {tuple(v_cat.shape)}"
        )

    ids = _normalize_bucket_ids(
        bucket_ids,
        batch=batch,
        heads=heads,
        seq=seq,
        device=q_cat.device,
    )
    if ids is not None and ids.shape[2] != seq:
        raise ValueError(
            "bucket_ids sequence length does not match the gathered q sequence"
        )
    return q_cat, k_cat, v_cat, ids, q_sizes, chosen_layout


# ---------------------------------------------------------------------------
# Public functional API
# ---------------------------------------------------------------------------


def cross_shard_bucket_attention(
    q: Any = None,
    k: Any = None,
    v: Any = None,
    bucket_ids: Any = None,
    shard_sizes: Optional[Union[int, Sequence[int]]] = None,
    num_shards: Optional[Union[int, Sequence[int]]] = None,
    *,
    query: Any = None,
    key: Any = None,
    value: Any = None,
    buckets: Any = None,
    query_bucket_ids: Any = None,
    q_buckets: Any = None,
    key_bucket_ids: Any = None,
    key_buckets: Any = None,
    num_partitions: Optional[Union[int, Sequence[int]]] = None,
    shard_offsets: Optional[Sequence[int]] = None,
    layout: Optional[str] = None,
    scale: Optional[float] = None,
    causal: bool = False,
    is_causal: Optional[bool] = None,
    key_padding_mask: Any = None,
    query_padding_mask: Any = None,
    attention_mask: Any = None,
    attn_mask: Any = None,
    mask: Any = None,
    reduction: str = "gather",
    reduce_mode: Optional[str] = None,
    return_attention_weights: bool = False,
    need_weights: Optional[bool] = None,
    return_shards: bool = False,
    num_heads: Optional[int] = None,
) -> Any:
    """Bucket attention over simulated CPU shards.

    Parameters
    ----------
    q, k, v:
        Global tensors or lists of per-shard tensors.  A list is concatenated
        in shard order, which is the local "all-gather" needed to make each
        bucket's key set complete.
    bucket_ids:
        Global bucket assignment.  It is shared by all shards by construction.
    shard_sizes / num_shards:
        The simulated partition.  The numerical result is independent of the
        partition, as required for exact alignment.
    return_shards:
        If true, return the output split back according to the simulated
        partition instead of a single concatenated tensor.

    The returned layout matches the input layout.  If attention weights are
    requested, the function returns ``(output, weights)`` where weights use
    the ordinary ``[B,H,N,N]`` layout (or the unbatched equivalent).
    """

    if q is None:
        q = query
    if k is None:
        k = key
    if v is None:
        v = value
    if q is None or k is None or v is None:
        raise ValueError("q/k/v (or query/key/value) must be provided")
    if is_causal is not None:
        causal = bool(is_causal)
    if bucket_ids is None:
        if query_bucket_ids is not None:
            bucket_ids = query_bucket_ids
        elif q_buckets is not None:
            bucket_ids = q_buckets
        elif buckets is not None:
            bucket_ids = buckets
    if key_bucket_ids is None and key_buckets is not None:
        key_bucket_ids = key_buckets
    if num_shards is None and num_partitions is not None:
        num_shards = num_partitions
    if shard_sizes is None and shard_offsets is not None:
        offsets = [int(x) for x in shard_offsets]
        if not offsets or offsets[0] != 0:
            raise ValueError("shard_offsets must start with 0")
        shard_sizes = [
            offsets[i + 1] - offsets[i] for i in range(len(offsets) - 1)
        ]
    if attention_mask is None:
        if attn_mask is not None:
            attention_mask = attn_mask
        elif mask is not None:
            attention_mask = mask

    if need_weights is not None:
        return_attention_weights = bool(need_weights)

    q_cat, k_cat, v_cat, ids, inferred_sizes, chosen_layout = _prepare_inputs(
        q,
        k,
        v,
        bucket_ids,
        layout=layout,
        num_heads=num_heads,
    )

    seq = int(q_cat.shape[2])
    if _is_shard_sequence(q):
        sizes = inferred_sizes
        if shard_sizes is not None or num_shards is not None:
            requested = _resolve_shard_sizes(
                seq, shard_sizes=shard_sizes, num_shards=num_shards
            )
            if requested != sizes:
                raise ValueError(
                    "shard_sizes/num_shards disagree with the list of q shards"
                )
    else:
        sizes = _resolve_shard_sizes(
            seq, shard_sizes=shard_sizes, num_shards=num_shards
        )

    if key_padding_mask is not None:
        key_padding_mask = _normalize_padding_mask(
            key_padding_mask,
            batch=int(q_cat.shape[0]),
            heads=int(q_cat.shape[1]),
            seq=seq,
            device=q_cat.device,
            name="key_padding_mask",
        )
    if query_padding_mask is not None:
        query_padding_mask = _normalize_padding_mask(
            query_padding_mask,
            batch=int(q_cat.shape[0]),
            heads=int(q_cat.shape[1]),
            seq=seq,
            device=q_cat.device,
            name="query_padding_mask",
        )
    if attention_mask is not None:
        attention_mask = _normalize_attention_mask(
            attention_mask,
            batch=int(q_cat.shape[0]),
            heads=int(q_cat.shape[1]),
            seq=seq,
            device=q_cat.device,
        )
    if key_bucket_ids is not None:
        key_bucket_ids = _normalize_bucket_ids(
            key_bucket_ids,
            batch=int(q_cat.shape[0]),
            heads=int(q_cat.shape[1]),
            seq=seq,
            device=q_cat.device,
        )

    # Explicitly reconstruct the per-bucket global key/value view.  In a
    # distributed implementation this step is an all-gather/all-reduce of
    # bucket memberships; in CPU simulation concatenation in sequence order
    # yields the same global key order as the single-replica reference.
    q_shards = _split_along_dim(q_cat, sizes, dim=2)
    k_shards = _split_along_dim(k_cat, sizes, dim=2)
    v_shards = _split_along_dim(v_cat, sizes, dim=2)
    gathered_q = torch.cat(q_shards, dim=2)
    gathered_k = torch.cat(k_shards, dim=2)
    gathered_v = torch.cat(v_shards, dim=2)

    out, weights = _bucket_attention_core(
        gathered_q,
        gathered_k,
        gathered_v,
        ids,
        key_bucket_ids,
        scale=scale,
        causal=causal,
        key_padding_mask=key_padding_mask,
        query_padding_mask=query_padding_mask,
        attention_mask=attention_mask,
        return_weights=return_attention_weights,
    )

    if return_shards:
        out_parts = _split_along_dim(out, sizes, dim=2)
        out_value: Any = [_from_bhnd(part, chosen_layout) for part in out_parts]
    else:
        out_value = _from_bhnd(out, chosen_layout)

    if return_attention_weights:
        # Attention weights need the same layout handling as q, except the
        # last dimension is a key index, not head_dim.
        w_meta = chosen_layout
        if w_meta == "nd":
            weights_value = weights[0, 0]
        elif w_meta == "bnd":
            weights_value = weights[:, 0]
        elif w_meta == "nhd":
            weights_value = weights[0]
        elif w_meta == "bhnd":
            weights_value = weights
        elif w_meta == "bnhd":
            weights_value = weights.permute(0, 2, 1, 3)
        elif w_meta == "nbhd":
            weights_value = weights.permute(2, 0, 1, 3)
        else:
            weights_value = weights.permute(2, 1, 0, 3)
        return out_value, weights_value
    return out_value


def central_bucket_attention(
    q: Any = None,
    k: Any = None,
    v: Any = None,
    bucket_ids: Any = None,
    *args: Any,
    **kwargs: Any,
) -> Any:
    """Single-replica centralized reference implementation."""

    if q is None:
        q = kwargs.pop("query", None)
    if k is None:
        k = kwargs.pop("key", None)
    if v is None:
        v = kwargs.pop("value", None)
    if q is None or k is None or v is None:
        raise ValueError("q/k/v (or query/key/value) must be provided")
    kwargs.pop("shard_sizes", None)
    kwargs.pop("num_shards", None)
    kwargs.pop("num_partitions", None)
    kwargs.pop("shard_offsets", None)
    kwargs.pop("return_shards", None)
    return cross_shard_bucket_attention(
        q,
        k,
        v,
        bucket_ids,
        shard_sizes=None,
        num_shards=None,
        **kwargs,
    )


# Aliases used by different training frameworks.
bucket_attention = cross_shard_bucket_attention
bucket_attention_alignment = cross_shard_bucket_attention
bucket_attention_forward = cross_shard_bucket_attention
full_bucket_attention = central_bucket_attention
reference_bucket_attention = central_bucket_attention
centralized_bucket_attention = central_bucket_attention
sharded_bucket_attention = cross_shard_bucket_attention
align_bucket_attention = cross_shard_bucket_attention
cross_shard_align_bucket_attention = cross_shard_bucket_attention
cross_shard_bucket_attention_alignment = cross_shard_bucket_attention
cross_shard_attention = cross_shard_bucket_attention
sharded_attention = cross_shard_bucket_attention
align_sharded_attention = cross_shard_bucket_attention
bucket_attention_reference = central_bucket_attention
bucketized_attention = cross_shard_bucket_attention


def verify_bucket_alignment(
    output_sharded: Any,
    output_reference: Any,
    *,
    atol: float = 1e-6,
) -> Tuple[bool, float]:
    """Return ``(ok, max_abs_error)`` for two output tensors."""

    a = torch.as_tensor(output_sharded)
    b = torch.as_tensor(output_reference)
    if a.shape != b.shape:
        raise ValueError(
            f"output shapes differ: {tuple(a.shape)} vs {tuple(b.shape)}"
        )
    if a.numel() == 0:
        return True, 0.0
    error = (a.to(torch.float64) - b.to(torch.float64)).abs().max().item()
    return bool(error <= atol), float(error)


def max_abs_error(a: Any, b: Any) -> float:
    """Maximum absolute difference between two tensors."""

    lhs = torch.as_tensor(a)
    rhs = torch.as_tensor(b)
    if lhs.shape != rhs.shape:
        raise ValueError(
            f"tensor shapes differ: {tuple(lhs.shape)} vs {tuple(rhs.shape)}"
        )
    if lhs.numel() == 0:
        return 0.0
    return float((lhs.to(torch.float64) - rhs.to(torch.float64)).abs().max().item())


def assert_bucket_alignment(
    output_sharded: Any,
    output_reference: Any,
    *,
    atol: float = 1e-6,
) -> None:
    """Raise ``AssertionError`` when the two tensors exceed ``atol``."""

    ok, error = verify_bucket_alignment(
        output_sharded, output_reference, atol=atol
    )
    if not ok:
        raise AssertionError(
            f"bucket attention misalignment: max_abs_error={error:.9g} > {atol:.9g}"
        )


# ---------------------------------------------------------------------------
# nn.Module host
# ---------------------------------------------------------------------------


class CrossShardBucketAttention(nn.Module):
    """Projection + hash-bucket attention layer for CPU training hosts.

    The layer owns the usual four projections (query, key, value and output).
    Hash assignments are computed once from the global token ids *before* the
    sequence is partitioned, so a token always lands in the same bucket on
    every shard.  Every query then attends to the complete bucket key set
    gathered from all shards.

    Parameters
    ----------
    d_model:
        Input/output hidden width.
    num_heads:
        Number of attention heads.
    num_buckets:
        Number of hash buckets.  It may exceed the sequence length; unused
        buckets are simply empty and have no queries.
    head_dim:
        Optional explicit per-head width (defaults to ``d_model/num_heads``).
    causal:
        If true, a query may only attend to keys whose global sequence
        position is less than or equal to its own position (in addition to
        the bucket constraint).
    """

    def __init__(
        self,
        d_model: Optional[int] = None,
        num_heads: Optional[int] = None,
        num_buckets: Optional[int] = None,
        *,
        head_dim: Optional[int] = None,
        embed_dim: Optional[int] = None,
        n_heads: Optional[int] = None,
        n_buckets: Optional[int] = None,
        d_k: Optional[int] = None,
        bias: bool = True,
        use_bias: Optional[bool] = None,
        dropout: float = 0.0,
        causal: bool = False,
        is_causal: Optional[bool] = None,
        use_causal_mask: Optional[bool] = None,
        batch_first: bool = True,
        hash_salt: int = 0,
        hash_fn: Optional[Callable[[Tensor, int, int], Tensor]] = None,
        device: Optional[Union[str, torch.device]] = None,
        dtype: Optional[torch.dtype] = None,
    ) -> None:
        super().__init__()
        if d_model is None:
            d_model = embed_dim
        if num_heads is None:
            num_heads = n_heads
        if num_buckets is None:
            num_buckets = n_buckets if n_buckets is not None else 64
        if head_dim is None:
            head_dim = d_k
        if use_bias is not None:
            bias = bool(use_bias)
        if is_causal is not None:
            causal = bool(is_causal)
        if use_causal_mask is not None:
            causal = bool(use_causal_mask)
        if dropout is None:
            dropout = 0.0
        if d_model is None:
            raise ValueError("d_model (or embed_dim) must be provided")
        if num_heads is None:
            raise ValueError("num_heads (or n_heads) must be provided")
        if d_model <= 0:
            raise ValueError("d_model must be positive")
        if num_heads <= 0:
            raise ValueError("num_heads must be positive")
        if head_dim is None:
            if d_model % num_heads != 0:
                raise ValueError(
                    "d_model must be divisible by num_heads when head_dim is omitted"
                )
            head_dim = d_model // num_heads
        if head_dim <= 0:
            raise ValueError("head_dim must be positive")
        if num_buckets <= 0:
            raise ValueError("num_buckets must be positive")
        if not 0.0 <= dropout <= 1.0:
            raise ValueError("dropout must be in [0, 1]")

        self.d_model = int(d_model)
        self.num_heads = int(num_heads)
        self.head_dim = int(head_dim)
        self.inner_dim = self.num_heads * self.head_dim
        self.num_buckets = int(num_buckets)
        self.causal = bool(causal)
        self.batch_first = bool(batch_first)
        self.hash_salt = int(hash_salt)
        self.hash_fn = hash_fn

        factory_kwargs = {}
        if device is not None:
            factory_kwargs["device"] = device
        if dtype is not None:
            factory_kwargs["dtype"] = dtype

        # Keep the conventional projection names because optimizers and
        # state-dict consumers commonly look for them.
        self.q_proj = nn.Linear(self.d_model, self.inner_dim, bias=bias, **factory_kwargs)
        self.k_proj = nn.Linear(self.d_model, self.inner_dim, bias=bias, **factory_kwargs)
        self.v_proj = nn.Linear(self.d_model, self.inner_dim, bias=bias, **factory_kwargs)
        self.out_proj = nn.Linear(self.inner_dim, self.d_model, bias=bias, **factory_kwargs)
        self.dropout = nn.Dropout(dropout)

    @property
    def embed_dim(self) -> int:
        return self.d_model

    @property
    def n_heads(self) -> int:
        return self.num_heads

    @property
    def n_buckets(self) -> int:
        return self.num_buckets

    @property
    def d_k(self) -> int:
        return self.head_dim

    @property
    def head_size(self) -> int:
        return self.head_dim

    @property
    def d_v(self) -> int:
        return self.head_dim

    # Read-only aliases for frameworks that use alternative names.
    @property
    def query(self) -> nn.Linear:
        return self.q_proj

    @property
    def key(self) -> nn.Linear:
        return self.k_proj

    @property
    def value(self) -> nn.Linear:
        return self.v_proj

    @property
    def query_proj(self) -> nn.Linear:
        return self.q_proj

    @property
    def key_proj(self) -> nn.Linear:
        return self.k_proj

    @property
    def value_proj(self) -> nn.Linear:
        return self.v_proj

    @property
    def to_q(self) -> nn.Linear:
        return self.q_proj

    @property
    def to_k(self) -> nn.Linear:
        return self.k_proj

    @property
    def to_v(self) -> nn.Linear:
        return self.v_proj

    @property
    def to_out(self) -> nn.Linear:
        return self.out_proj

    @property
    def proj(self) -> nn.Linear:
        return self.out_proj

    @property
    def Wq(self) -> nn.Linear:
        return self.q_proj

    @property
    def Wk(self) -> nn.Linear:
        return self.k_proj

    @property
    def Wv(self) -> nn.Linear:
        return self.v_proj

    @property
    def Wo(self) -> nn.Linear:
        return self.out_proj

    @property
    def query_weight(self) -> Tensor:
        return self.q_proj.weight

    @property
    def key_weight(self) -> Tensor:
        return self.k_proj.weight

    @property
    def value_weight(self) -> Tensor:
        return self.v_proj.weight

    @property
    def out_weight(self) -> Tensor:
        return self.out_proj.weight

    @property
    def q_weight(self) -> Tensor:
        return self.q_proj.weight

    @property
    def k_weight(self) -> Tensor:
        return self.k_proj.weight

    @property
    def v_weight(self) -> Tensor:
        return self.v_proj.weight

    @property
    def o_weight(self) -> Tensor:
        return self.out_proj.weight

    def _make_buckets(
        self,
        input_ids: Optional[Any],
        bucket_ids: Optional[Any],
        *,
        batch: int,
        seq: int,
        device: torch.device,
    ) -> Any:
        if bucket_ids is not None:
            return bucket_ids
        if input_ids is not None:
            if isinstance(input_ids, (list, tuple)):
                input_ids = torch.cat(
                    [torch.as_tensor(part, device=device) for part in input_ids],
                    dim=-1,
                )
            fn = self.hash_fn
            if fn is None:
                return hash_bucket_ids(
                    input_ids,
                    self.num_buckets,
                    salt=self.hash_salt,
                )
            try:
                return fn(input_ids, self.num_buckets, self.hash_salt)
            except TypeError:
                return fn(input_ids, self.num_buckets)
        # Deterministic fallback.  Real training hosts should pass token ids;
        # this keeps the layer usable for synthetic tensor-only tests.
        positions = torch.arange(seq, device=device)
        mixed = _mix_32(positions + self.hash_salt)
        ids = torch.remainder(mixed, self.num_buckets)
        return ids.reshape(1, seq).expand(batch, seq)

    def hash_bucket_ids(self, input_ids: Any) -> Tensor:
        """Assign stable bucket ids to token ids using this layer's config."""

        return hash_bucket_ids(
            input_ids, self.num_buckets, salt=self.hash_salt
        )

    def compute_bucket_ids(self, input_ids: Any) -> Tensor:
        return self.hash_bucket_ids(input_ids)

    def assign_bucket_ids(self, input_ids: Any) -> Tensor:
        return self.hash_bucket_ids(input_ids)

    def forward(
        self,
        x: Tensor,
        bucket_ids: Any = None,
        input_ids: Any = None,
        *,
        buckets: Any = None,
        query_bucket_ids: Any = None,
        q_buckets: Any = None,
        key_bucket_ids: Any = None,
        key_buckets: Any = None,
        key_input_ids: Any = None,
        num_shards: Optional[Union[int, Sequence[int]]] = None,
        num_partitions: Optional[Union[int, Sequence[int]]] = None,
        shard_sizes: Optional[Union[int, Sequence[int]]] = None,
        shard_offsets: Optional[Sequence[int]] = None,
        key_padding_mask: Any = None,
        query_padding_mask: Any = None,
        attention_mask: Any = None,
        attn_mask: Any = None,
        mask: Any = None,
        reduction: str = "gather",
        reduce_mode: Optional[str] = None,
        causal: Optional[bool] = None,
        is_causal: Optional[bool] = None,
        return_attention_weights: bool = False,
        need_weights: Optional[bool] = None,
        return_shards: bool = False,
        layout: Optional[str] = None,
    ) -> Any:
        if bucket_ids is None:
            if query_bucket_ids is not None:
                bucket_ids = query_bucket_ids
            elif q_buckets is not None:
                bucket_ids = q_buckets
            elif buckets is not None:
                bucket_ids = buckets
        if is_causal is not None and causal is None:
            causal = bool(is_causal)
        if key_bucket_ids is None and key_buckets is not None:
            key_bucket_ids = key_buckets
        if need_weights is not None:
            return_attention_weights = bool(need_weights)

        if x.ndim == 2:
            x_work = x.unsqueeze(0)
            squeeze_batch = True
        elif x.ndim == 3:
            if self.batch_first:
                x_work = x
            else:
                x_work = x.transpose(0, 1)
            squeeze_batch = False
        else:
            raise ValueError("x must have shape [N,D], [B,N,D], or [N,B,D]")

        batch, seq, width = x_work.shape
        if width != self.d_model:
            raise ValueError(f"expected input width {self.d_model}, got {width}")

        # Project once on the global hidden states.  Partitioning after the
        # projections is algebraically identical to projecting each shard.
        q = self.q_proj(x_work)
        k = self.k_proj(x_work)
        v = self.v_proj(x_work)
        q = q.reshape(batch, seq, self.num_heads, self.head_dim).permute(0, 2, 1, 3)
        k = k.reshape(batch, seq, self.num_heads, self.head_dim).permute(0, 2, 1, 3)
        v = v.reshape(batch, seq, self.num_heads, self.head_dim).permute(0, 2, 1, 3)

        buckets = self._make_buckets(
            input_ids,
            bucket_ids,
            batch=batch,
            seq=seq,
            device=x_work.device,
        )
        if key_input_ids is not None and key_bucket_ids is None:
            key_bucket_ids = self._make_buckets(
                key_input_ids,
                None,
                batch=batch,
                seq=seq,
                device=x_work.device,
            )

        use_causal = self.causal if causal is None else bool(causal)
        result = cross_shard_bucket_attention(
            q,
            k,
            v,
            buckets,
            key_bucket_ids=key_bucket_ids,
            num_partitions=num_partitions,
            shard_offsets=shard_offsets,
            shard_sizes=shard_sizes,
            num_shards=num_shards,
            layout="bhnd",
            causal=use_causal,
            key_padding_mask=key_padding_mask,
            query_padding_mask=query_padding_mask,
            attention_mask=attention_mask,
            attn_mask=attn_mask,
            mask=mask,
            reduction=reduction,
            reduce_mode=reduce_mode,
            return_attention_weights=return_attention_weights,
            return_shards=return_shards,
            num_heads=self.num_heads,
        )

        def finish(t: Tensor) -> Tensor:
            t = t.permute(0, 2, 1, 3).reshape(
                t.shape[0], t.shape[1], self.inner_dim
            )
            t = self.out_proj(t)
            t = self.dropout(t)
            return t

        if return_shards:
            parts = result[0] if return_attention_weights else result
            sizes = [int(part.shape[2]) for part in parts]
            global_out = finish(torch.cat(parts, dim=2))
            out_value = _split_along_dim(global_out, sizes, dim=2)
        else:
            out_value = result[0] if return_attention_weights else result
            out_value = finish(out_value)

        if return_attention_weights:
            weights = result[1]

        if squeeze_batch:
            if return_shards:
                out_value = [part.squeeze(0) for part in out_value]
            else:
                out_value = out_value.squeeze(0)

        if not squeeze_batch and x.ndim == 3 and not self.batch_first:
            if return_shards:
                out_value = [part.transpose(0, 1) for part in out_value]
            else:
                out_value = out_value.transpose(0, 1)

        if return_attention_weights:
            return out_value, weights
        return out_value


class CentralBucketAttention(CrossShardBucketAttention):
    """Reference counterpart of :class:`CrossShardBucketAttention`.

    It has exactly the same parameters and initialization order as the
    sharded layer, but always executes the centralized path.
    """

    def forward(
        self,
        x: Tensor,
        bucket_ids: Any = None,
        input_ids: Any = None,
        **kwargs: Any,
    ) -> Any:
        kwargs["num_shards"] = None
        kwargs["shard_sizes"] = None
        kwargs.pop("num_partitions", None)
        kwargs.pop("shard_offsets", None)
        kwargs.pop("return_shards", None)
        return super().forward(
            x,
            bucket_ids=bucket_ids,
            input_ids=input_ids,
            **kwargs,
        )


# Compatibility aliases used by various attention codebases.
BucketAttention = CrossShardBucketAttention
BucketAttentionLayer = CrossShardBucketAttention
BucketAttentionModule = CrossShardBucketAttention
BucketedAttention = CrossShardBucketAttention
BucketizedSelfAttention = CrossShardBucketAttention
CrossShardLocalAttention = CrossShardBucketAttention
CrossShardBucketAttentionLayer = CrossShardBucketAttention
HashBucketAttention = CrossShardBucketAttention
HashBucketSelfAttention = CrossShardBucketAttention
MultiShardBucketAttention = CrossShardBucketAttention
ShardedHashBucketAttention = CrossShardBucketAttention
ShardedBucketAttention = CrossShardBucketAttention
ShardedBucketAttentionLayer = CrossShardBucketAttention
ReferenceBucketAttention = CentralBucketAttention

