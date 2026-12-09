"""Paged and mixed-batch multi-head attention for CPU PyTorch."""

from __future__ import annotations

import math
from typing import Hashable, Optional, Sequence

import torch
import torch.nn as nn
import torch.nn.functional as F

from .cache import PagedKVCache
from .rope import RotaryEmbedding


TensorLike = torch.Tensor | Sequence[torch.Tensor]


def _as_list(value, name: str) -> list:
    if isinstance(value, torch.Tensor):
        if value.dim() == 0:
            return [value.item()]
        return value.tolist()
    if isinstance(value, (list, tuple)):
        return list(value)
    return [value]


def _ids_from(value, count: int, name: str) -> list[Hashable]:
    if value is None:
        if count == 1:
            return [0]
        raise ValueError(f"{name} is required for multiple sequences")
    ids = _as_list(value, name)
    if len(ids) == 1 and count > 1:
        ids = ids * count
    if len(ids) != count:
        raise ValueError(f"expected {count} {name}s, got {len(ids)}")
    return ids


def _split_flat_tensor(
    x: torch.Tensor,
    lengths: Sequence[int],
    *,
    name: str,
) -> list[torch.Tensor]:
    if x.dim() == 0:
        raise ValueError(f"{name} must have at least one dimension")
    total = int(x.shape[0])
    lens = [int(v) for v in lengths]
    if sum(lens) != total:
        raise ValueError(f"{name} has {total} rows but lengths sum to {sum(lens)}")
    parts: list[torch.Tensor] = []
    offset = 0
    for length in lens:
        if length < 0:
            raise ValueError(f"{name} lengths must be non-negative")
        parts.append(x[offset : offset + length])
        offset += length
    return parts


def _lengths_from(
    lengths,
    count: int,
    total: int,
    *,
    padded_length: Optional[int] = None,
    name: str = "query_lens",
) -> list[int]:
    if lengths is None:
        if padded_length is not None:
            return [int(padded_length)] * count
        if count == 1:
            return [int(total)]
        if total % count == 0:
            return [total // count] * count
        raise ValueError(f"{name} is required when rows are ragged")
    values = [int(v) for v in _as_list(lengths, name)]
    if len(values) != count:
        raise ValueError(f"expected {count} {name}, got {len(values)}")
    if any(v < 0 for v in values):
        raise ValueError(f"{name} must be non-negative")
    return values


def _normalize_sequence_tensor(
    x: torch.Tensor,
    *,
    heads: int,
    head_dim: int,
    name: str,
) -> tuple[torch.Tensor, str]:
    """Return a canonical [batch, sequence, heads, dim] or [sum, heads, dim]."""

    if x.dim() == 4:
        if x.shape[-1] != head_dim:
            raise ValueError(f"{name} last dimension must be {head_dim}")
        if x.shape[-2] == heads:
            return x, "4d"
        if x.shape[1] == heads:
            return x.transpose(1, 2).contiguous(), "4d"
        raise ValueError(f"{name} does not expose {heads} heads")
    if x.dim() == 3:
        if x.shape[-1] != head_dim or x.shape[-2] != heads:
            raise ValueError(
                f"{name} must be [tokens, {heads}, {head_dim}], got {tuple(x.shape)}"
            )
        return x, "3d"
    if x.dim() == 2:
        if x.shape[-1] != heads * head_dim:
            raise ValueError(f"{name} flattened width must be {heads * head_dim}")
        return x.reshape(x.shape[0], heads, head_dim), "2d"
    raise ValueError(f"{name} must have two to four dimensions")


def _split_positions(
    positions,
    lengths: Sequence[int],
    *,
    count: int,
    total: int,
    device: torch.device,
    name: str,
) -> list[Optional[torch.Tensor]]:
    if positions is None:
        return [None] * count
    if isinstance(positions, (list, tuple)) and len(positions) == count and any(
        isinstance(v, (list, tuple, torch.Tensor)) for v in positions
    ):
        parts = []
        for value, length in zip(positions, lengths):
            tensor = torch.as_tensor(value, dtype=torch.long, device=device).reshape(-1)
            if tensor.numel() != int(length):
                raise ValueError(f"{name} has the wrong length")
            parts.append(tensor)
        return parts

    tensor = torch.as_tensor(positions, dtype=torch.long, device=device)
    if tensor.dim() == 2:
        if tensor.shape[0] != count:
            raise ValueError(f"{name} batch dimension mismatch")
        parts = []
        for row, length in zip(tensor, lengths):
            if int(length) > row.numel():
                raise ValueError(f"{name} has the wrong length")
            parts.append(row[: int(length)])
        return parts
    if tensor.dim() == 1:
        return _split_flat_tensor(tensor, lengths, name=name)
    raise ValueError(f"{name} must be one- or two-dimensional")


def _rope_bucket(n: int) -> int:
    return max(0, int(n - 1).bit_length())


def _sdpa(
    query: torch.Tensor,
    key: torch.Tensor,
    value: torch.Tensor,
    mask: Optional[torch.Tensor],
    scale: float,
) -> torch.Tensor:
    if hasattr(F, "scaled_dot_product_attention"):
        try:
            return F.scaled_dot_product_attention(
                query,
                key,
                value,
                attn_mask=mask,
                dropout_p=0.0,
                is_causal=False,
                scale=scale,
            )
        except (TypeError, RuntimeError):
            pass
    scores = torch.matmul(query, key.transpose(-2, -1)) * scale
    if mask is not None:
        while mask.dim() < scores.dim():
            mask = mask.unsqueeze(1)
        scores = scores.masked_fill(~mask, float("-inf"))
    return torch.matmul(torch.softmax(scores, dim=-1), value)


def _single_sdpa(
    query: torch.Tensor,
    key: torch.Tensor,
    value: torch.Tensor,
    *,
    query_start: int,
    causal: bool,
    scale: float,
) -> torch.Tensor:
    """Attention for one request using explicit position masks."""

    q_len = int(query.shape[0])
    k_len = int(key.shape[0])
    if q_len == 0:
        return query.new_empty((0, query.shape[1], query.shape[2]))
    if k_len == 0:
        raise ValueError("cannot attend to an empty key/value sequence")
    if query.shape[1] != key.shape[1]:
        if query.shape[1] % key.shape[1] != 0:
            raise ValueError("query heads must be a multiple of KV heads")
        key = key.repeat_interleave(query.shape[1] // key.shape[1], dim=1)
        value = value.repeat_interleave(query.shape[1] // key.shape[1], dim=1)

    q = query.transpose(0, 1).unsqueeze(0)
    k = key.transpose(0, 1).unsqueeze(0)
    v = value.transpose(0, 1).unsqueeze(0)
    if causal:
        q_positions = torch.arange(q_len, device=query.device) + int(query_start)
        k_positions = torch.arange(k_len, device=query.device)
        mask = k_positions.unsqueeze(0) <= q_positions.unsqueeze(1)
        mask = mask.unsqueeze(0).unsqueeze(0)
    else:
        mask = None
    out = _sdpa(q, k, v, mask, scale)
    return out.squeeze(0).transpose(0, 1)


def _group_sdpa(
    queries: Sequence[torch.Tensor],
    keys: Sequence[torch.Tensor],
    values: Sequence[torch.Tensor],
    query_starts: Sequence[int],
    *,
    causal: bool,
    scale: float,
) -> tuple[list[torch.Tensor], int]:
    """Batch same-size-bucket requests without exposing padded keys."""

    batch = len(queries)
    max_q = max(int(q.shape[0]) for q in queries)
    max_k = max(int(k.shape[0]) for k in keys)
    heads = int(queries[0].shape[1])
    kv_heads = int(keys[0].shape[1])
    head_dim = int(queries[0].shape[2])
    dtype = queries[0].dtype
    device = queries[0].device
    if any(int(k.shape[0]) == 0 for k in keys):
        raise ValueError("cannot attend to an empty key/value sequence")
    if heads % kv_heads != 0:
        raise ValueError("query heads must be a multiple of KV heads")

    q_pad = torch.zeros((batch, max_q, heads, head_dim), dtype=dtype, device=device)
    k_pad = torch.zeros((batch, max_k, kv_heads, head_dim), dtype=dtype, device=device)
    v_pad = torch.zeros_like(k_pad)
    q_lens = torch.empty(batch, dtype=torch.long, device=device)
    k_lens = torch.empty(batch, dtype=torch.long, device=device)
    starts = torch.empty(batch, dtype=torch.long, device=device)
    for i, (q, k, v) in enumerate(zip(queries, keys, values)):
        q_len = int(q.shape[0])
        k_len = int(k.shape[0])
        q_pad[i, :q_len].copy_(q.to(dtype=dtype))
        k_pad[i, :k_len].copy_(k.to(dtype=dtype))
        v_pad[i, :k_len].copy_(v.to(dtype=dtype))
        q_lens[i] = q_len
        k_lens[i] = k_len
        starts[i] = int(query_starts[i])
    if kv_heads != heads:
        repeat = heads // kv_heads
        k_pad = k_pad.repeat_interleave(repeat, dim=2)
        v_pad = v_pad.repeat_interleave(repeat, dim=2)

    q_pos = starts[:, None] + torch.arange(max_q, device=device)[None, :]
    k_pos = torch.arange(max_k, device=device)[None, :]
    valid_k = k_pos < k_lens[:, None]
    if causal:
        mask = k_pos[:, None, :] <= q_pos[:, :, None]
        mask = mask & valid_k[:, None, :]
    else:
        mask = valid_k[:, None, :].expand(batch, max_q, max_k)
    valid_q = torch.arange(max_q, device=device)[None, :] < q_lens[:, None]
    # Keep padded query rows finite.  Their outputs are discarded below.
    mask = mask.clone()
    mask[~valid_q, 0] = True

    out = _sdpa(
        q_pad.transpose(1, 2),
        k_pad.transpose(1, 2),
        v_pad.transpose(1, 2),
        mask[:, None, :, :],
        scale,
    )
    out = out.transpose(1, 2)
    outputs = [out[i, : int(queries[i].shape[0])].clone() for i in range(batch)]
    return outputs, batch


def mixed_attention_forward(
    queries: Sequence[torch.Tensor],
    keys: Sequence[torch.Tensor],
    values: Sequence[torch.Tensor],
    query_starts: Optional[Sequence[int]] = None,
    *,
    causal: bool = True,
    scale: Optional[float] = None,
) -> tuple[list[torch.Tensor], dict[str, int]]:
    """Run one mixed-batch attention call on already gathered KV sequences.

    Sequences are grouped by power-of-two query and context length buckets.
    Each group uses padded dense SDPA with an explicit per-request mask.  No
    request can see another request's keys, even when one request is one token
    long and another spans thousands of tokens.
    """

    query_list = list(queries)
    key_list = list(keys)
    value_list = list(values)
    batch = len(query_list)
    if len(key_list) != batch or len(value_list) != batch:
        raise ValueError("queries, keys and values must have the same batch size")
    if batch == 0:
        return [], {"groups": 0, "batched_sequences": 0, "max_group_size": 0}
    if query_starts is None:
        query_starts = [int(k.shape[0]) - int(q.shape[0]) for q, k in zip(query_list, key_list)]
    if len(query_starts) != batch:
        raise ValueError("query_starts batch dimension mismatch")
    if scale is None:
        scale = 1.0 / math.sqrt(float(query_list[0].shape[-1]))

    buckets: dict[tuple[int, int], list[int]] = {}
    for i, (q, k) in enumerate(zip(query_list, key_list)):
        if q.dim() != 3 or k.dim() != 3 or value_list[i].dim() != 3:
            raise ValueError("expected [tokens, heads, head_dim] tensors")
        if q.shape[0] == 0:
            raise ValueError("query length must be positive")
        if k.shape[0] == 0:
            raise ValueError("key/value length must be positive")
        if causal and int(query_starts[i]) + int(q.shape[0]) > int(k.shape[0]):
            raise ValueError(
                "a causal query position has no corresponding cached key"
            )
        bucket = (_rope_bucket(int(q.shape[0])), _rope_bucket(int(k.shape[0])))
        buckets.setdefault(bucket, []).append(i)

    outputs: list[Optional[torch.Tensor]] = [None] * batch
    grouped_sequences = 0
    max_group = 0
    for indices in buckets.values():
        group = _group_sdpa(
            [query_list[i] for i in indices],
            [key_list[i] for i in indices],
            [value_list[i] for i in indices],
            [int(query_starts[i]) for i in indices],
            causal=causal,
            scale=scale,
        )
        group_outputs, group_size = group
        for index, output in zip(indices, group_outputs):
            outputs[index] = output
        grouped_sequences += group_size
        max_group = max(max_group, group_size)
    return [output for output in outputs if output is not None], {
        "groups": len(buckets),
        "batched_sequences": grouped_sequences,
        "max_group_size": max_group,
    }


def contiguous_attention(
    query: TensorLike,
    key: TensorLike,
    value: TensorLike,
    *,
    query_lens=None,
    context_lens=None,
    query_starts=None,
    causal: bool = True,
    scale: Optional[float] = None,
) -> torch.Tensor | list[torch.Tensor]:
    """Attention over contiguous per-request KV tensors.

    This is useful as a numerical reference and for distillation teachers.
    Inputs may be ``[batch, seq, heads, dim]``, ``[sum_seq, heads, dim]`` or
    explicit lists of 2-D/3-D per-request tensors.
    """

    def canonical(x):
        if isinstance(x, (list, tuple)):
            return [t if t.dim() == 3 else t.unsqueeze(0) for t in x]
        if x.dim() == 4:
            return [x[i] for i in range(x.shape[0])]
        if x.dim() == 3:
            return [x]
        raise ValueError("expected 3-D or 4-D tensors")

    q_list = canonical(query)
    k_list = canonical(key)
    v_list = canonical(value)
    if len(q_list) == 1 and len(k_list) > 1:
        q_list = q_list * len(k_list)
    if len(q_list) != len(k_list) or len(k_list) != len(v_list):
        raise ValueError("query, key and value request counts disagree")
    starts = query_starts
    if starts is None:
        if context_lens is None:
            starts = [int(k.shape[0]) - int(q.shape[0]) for q, k in zip(q_list, k_list)]
        else:
            starts = [
                int(k_len) - int(q.shape[0])
                for k_len, q in zip(_as_list(context_lens, "context_lens"), q_list)
            ]
    outputs, _ = mixed_attention_forward(
        q_list, k_list, v_list, starts, causal=causal, scale=scale
    )
    if isinstance(query, (list, tuple)):
        return outputs
    if query.dim() == 4:
        return torch.stack(outputs, dim=0)
    return outputs[0]


class PagedAttention(nn.Module):
    """Multi-head attention over a :class:`PagedKVCache`.

    ``PagedAttention`` applies RoPE to new keys before caching and to queries
    at their absolute positions.  Therefore a request produces the same result
    regardless of page size, physical page order, prefix sharing or batch
    grouping.
    """

    def __init__(
        self,
        num_heads: int = 8,
        head_dim: int = 64,
        *,
        num_kv_heads: Optional[int] = None,
        scale: Optional[float] = None,
        use_rope: bool = True,
        rope_theta: float = 10_000.0,
        rope_base: Optional[float] = None,
        rope_dim: Optional[int] = None,
        rope_interleaved: bool = False,
        dtype: torch.dtype = torch.float32,
        device: Optional[torch.device | str] = None,
        rotary_emb: Optional[RotaryEmbedding] = None,
        rope: Optional[RotaryEmbedding] = None,
    ) -> None:
        super().__init__()
        if int(num_heads) <= 0 or int(head_dim) <= 0:
            raise ValueError("num_heads and head_dim must be positive")
        self.num_heads = int(num_heads)
        self.num_kv_heads = int(num_kv_heads) if num_kv_heads is not None else int(num_heads)
        if self.num_heads % self.num_kv_heads != 0:
            raise ValueError("num_heads must be a multiple of num_kv_heads")
        self.head_dim = int(head_dim)
        self.scale = float(scale) if scale is not None else 1.0 / math.sqrt(self.head_dim)
        if rotary_emb is not None and rope is not None:
            raise ValueError("rotary_emb and rope are aliases; supply only one")
        external_rope = rotary_emb if rotary_emb is not None else rope
        self.use_rope = bool(use_rope or external_rope is not None)
        base = rope_base if rope_base is not None else rope_theta
        dim = (
            int(external_rope.dim)
            if external_rope is not None
            else int(rope_dim) if rope_dim is not None else self.head_dim
        )
        if self.use_rope:
            if dim > self.head_dim:
                raise ValueError("rope_dim cannot exceed head_dim")
            if dim % 2 != 0:
                raise ValueError("rope_dim must be even")
        self.rope_dim = dim
        if external_rope is not None:
            self.rotary = external_rope
        else:
            self.rotary = (
                RotaryEmbedding(
                    dim,
                    base=base,
                    interleaved=rope_interleaved,
                    device=torch.device(device) if device is not None else None,
                    dtype=dtype,
                )
                if self.use_rope
                else None
            )
        self.last_stats: dict[str, int] = {}

    def _apply_rope(self, x: torch.Tensor, positions: torch.Tensor) -> torch.Tensor:
        if self.rotary is None:
            return x
        cos, sin = self.rotary.get_cos_sin(
            positions, device=x.device, dtype=x.dtype
        )
        rotated = x
        if self.rope_dim < self.head_dim:
            prefix = self.rotary.apply(x[..., : self.rope_dim], cos, sin)
            rotated = torch.cat((prefix, x[..., self.rope_dim :]), dim=-1)
        else:
            rotated = self.rotary.apply(x, cos, sin)
        return rotated

    def _apply_rope_many(
        self,
        tensors: Sequence[torch.Tensor],
        positions: Sequence[torch.Tensor],
    ) -> list[torch.Tensor]:
        if self.rotary is None or len(tensors) == 0:
            return list(tensors)
        if len(tensors) != len(positions):
            raise ValueError("tensor and position request counts disagree")
        if len(tensors) == 1:
            return [self._apply_rope(tensors[0], positions[0])]
        lengths = [int(tensor.shape[0]) for tensor in tensors]
        flat = torch.cat(list(tensors), dim=0)
        flat_positions = torch.cat(list(positions), dim=0)
        rotated = self._apply_rope(flat, flat_positions)
        parts: list[torch.Tensor] = []
        offset = 0
        for length in lengths:
            parts.append(rotated[offset : offset + length])
            offset += length
        return parts

    def _reshape_output(
        self,
        outputs: list[torch.Tensor],
        *,
        layout: str,
        query: torch.Tensor,
        q_lens: Sequence[int],
        heads_first: bool = False,
    ):
        if layout == "4d":
            batch = int(query.shape[0])
            max_len = int(query.shape[1])
            result = query.new_zeros(
                (batch, max_len, self.num_heads, self.head_dim)
            )
            for i, (output, length) in enumerate(zip(outputs, q_lens)):
                result[i, : int(length)].copy_(output)
            return result.transpose(1, 2).contiguous() if heads_first else result
        if layout == "3d":
            if len(outputs) == 1:
                return outputs[0]
            return torch.cat(outputs, dim=0)
        if layout == "2d":
            flat = outputs[0] if len(outputs) == 1 else torch.cat(outputs, dim=0)
            return flat.reshape(flat.shape[0], self.num_heads * self.head_dim)
        raise ValueError(f"unknown query layout {layout!r}")

    def forward(
        self,
        query: torch.Tensor,
        key: Optional[torch.Tensor] = None,
        value: Optional[torch.Tensor] = None,
        cache: Optional[PagedKVCache] = None,
        request_ids=None,
        positions=None,
        query_lens=None,
        context_lens=None,
        append: bool = True,
        causal: bool = True,
        scale: Optional[float] = None,
        query_is_rotated: bool = False,
        key_is_rotated: bool = False,
        kv_lens=None,
        kv_positions=None,
        return_list: bool = False,
    ):
        """Cache new KV rows and return attention features.

        ``query`` may be ``[batch, seq, heads, dim]`` or
        ``[sum_seq, heads, dim]``.  When ``key``/``value`` are supplied,
        ``cache`` receives them before attention.  If no key/value is supplied,
        the cache already contains the full KV context.
        """

        # Be tolerant of the common positional shorthand
        # ``attention(query, cache, request_ids)``.
        heads_first = (
            query.dim() == 4
            and query.shape[-2] != self.num_heads
            and query.shape[1] == self.num_heads
        )
        if isinstance(key, PagedKVCache):
            if request_ids is None and value is not None:
                request_ids = value
            cache = key
            key = None
            value = None

        query, layout = _normalize_sequence_tensor(
            query,
            heads=self.num_heads,
            head_dim=self.head_dim,
            name="query",
        )
        if layout == "4d":
            batch, padded_len = int(query.shape[0]), int(query.shape[1])
            q_lengths = _lengths_from(
                query_lens,
                batch,
                batch * padded_len,
                padded_length=padded_len,
                name="query_lens",
            )
            if any(length > padded_len for length in q_lengths):
                raise ValueError("a query length exceeds the padded sequence length")
            q_list = [query[i, : q_lengths[i]] for i in range(batch)]
            total_q = sum(q_lengths)
        else:
            total_q = int(query.shape[0])
            if request_ids is None and query_lens is not None:
                count = len(_as_list(query_lens, "query_lens"))
            else:
                count = len(_as_list(request_ids, "request_ids")) if request_ids is not None else 1
            q_lengths = _lengths_from(
                query_lens, count, total_q, name="query_lens"
            )
            q_list = _split_flat_tensor(query, q_lengths, name="query")
        batch = len(q_list)
        if request_ids is None and cache is not None and len(cache) == 1:
            request_ids = next(iter(cache.block_tables))
        if cache is None and request_ids is None:
            ids = [None] * batch
        else:
            ids = _ids_from(request_ids, batch, "request_id")

        key_list: Optional[list[torch.Tensor]] = None
        value_list: Optional[list[torch.Tensor]] = None
        if key is not None or value is not None:
            if key is None or value is None:
                raise ValueError("key and value must be supplied together")
            key_c, key_layout = _normalize_sequence_tensor(
                key,
                heads=self.num_kv_heads,
                head_dim=self.head_dim,
                name="key",
            )
            value_c, value_layout = _normalize_sequence_tensor(
                value,
                heads=self.num_kv_heads,
                head_dim=self.head_dim,
                name="value",
            )
            if key_layout != value_layout:
                raise ValueError("key and value layouts disagree")
            if key_layout == "4d":
                if int(key_c.shape[0]) != batch:
                    raise ValueError("key/value batch size disagrees with query")
                if kv_lens is not None:
                    kv_lengths = _lengths_from(
                        kv_lens,
                        batch,
                        int(key_c.shape[0] * key_c.shape[1]),
                        name="kv_lens",
                    )
                elif cache is not None:
                    kv_lengths = list(q_lengths)
                else:
                    kv_lengths = [int(key_c.shape[1])] * batch
                key_list = [key_c[i, : kv_lengths[i]] for i in range(batch)]
                value_list = [value_c[i, : kv_lengths[i]] for i in range(batch)]
            else:
                if kv_lens is not None:
                    kv_lengths = _lengths_from(
                        kv_lens, batch, int(key_c.shape[0]), name="kv_lens"
                    )
                elif batch == 1:
                    kv_lengths = [int(key_c.shape[0])]
                elif int(key_c.shape[0]) == sum(q_lengths):
                    kv_lengths = list(q_lengths)
                elif int(key_c.shape[0]) % batch == 0:
                    kv_lengths = [int(key_c.shape[0]) // batch] * batch
                else:
                    raise ValueError("key/value rows cannot be split across requests")
                key_list = _split_flat_tensor(key_c, kv_lengths, name="key")
                value_list = _split_flat_tensor(value_c, kv_lengths, name="value")
            if (
                cache is not None
                and append
                and any(
                    int(k.shape[0]) != int(q.shape[0])
                    for k, q in zip(key_list, q_list)
                )
            ):
                raise ValueError(
                    "cache append expects one new KV row per query row"
                )
        else:
            kv_lengths = q_lengths

        query_positions = _split_positions(
            positions,
            q_lengths,
            count=batch,
            total=total_q,
            device=query.device,
            name="positions",
        )

        if cache is None:
            if key_list is None or value_list is None:
                raise ValueError("cache or a full key/value context is required")
            old_starts = [
                max(0, int(k.shape[0]) - int(q.shape[0]))
                for q, k in zip(q_list, key_list)
            ]
            if query_positions[0] is None:
                query_positions = [
                    torch.arange(
                        old_starts[i],
                        old_starts[i] + q_lengths[i],
                        dtype=torch.long,
                        device=query.device,
                    )
                    for i in range(batch)
                ]
            if not query_is_rotated and self.rotary is not None:
                q_list = self._apply_rope_many(q_list, query_positions)
            if not key_is_rotated and self.rotary is not None:
                key_list = self._apply_rope_many(
                    key_list,
                    [
                        torch.arange(
                            k.shape[0], dtype=torch.long, device=k.device
                        )
                        for k in key_list
                    ],
                )
            outputs, stats = mixed_attention_forward(
                q_list,
                key_list,
                value_list,
                old_starts,
                causal=causal,
                scale=self.scale if scale is None else scale,
            )
            self.last_stats = stats
            if return_list:
                return outputs
            return self._reshape_output(
                outputs,
                layout=layout,
                query=query,
                q_lens=q_lengths,
                heads_first=heads_first,
            )

        if key_list is not None and append:
            old_starts = [cache.sequence_length(rid) for rid in ids]
            kv_pos = _split_positions(
                kv_positions,
                kv_lengths,
                count=batch,
                total=sum(kv_lengths),
                device=key_list[0].device,
                name="kv_positions",
            )
            if kv_pos[0] is None:
                if query_positions[0] is not None:
                    kv_pos = query_positions
                else:
                    kv_pos = [
                        torch.arange(
                            old_starts[i],
                            old_starts[i] + kv_lengths[i],
                            dtype=torch.long,
                            device=key_list[i].device,
                        )
                        for i in range(batch)
                    ]
            rotate_new_keys = False
            if self.rotary is not None and not key_is_rotated:
                if cache.keys_rotated is True or (
                    cache.keys_rotated is None and all(start == 0 for start in old_starts)
                ):
                    rotate_new_keys = True
            if rotate_new_keys:
                key_list = self._apply_rope_many(key_list, kv_pos)
            for rid, k, v in zip(ids, key_list, value_list):
                cache.append(rid, k, v)
            cache.mark_keys_rotated(key_is_rotated or rotate_new_keys)
        elif key_list is not None and not append:
            old_starts = [
                max(
                    0,
                    cache.sequence_length(rid) - int(q.shape[0]),
                )
                for rid, q in zip(ids, q_list)
            ]
        else:
            old_starts = [
                cache.sequence_length(rid) - int(q.shape[0])
                for rid, q in zip(ids, q_list)
            ]

        if context_lens is not None:
            computed_lens = [int(v) for v in _as_list(context_lens, "context_lens")]
        else:
            computed_lens = [cache.sequence_length(rid) for rid in ids]
        if len(computed_lens) != batch:
            raise ValueError("context_lens batch dimension mismatch")
        if any(k_len <= 0 for k_len in computed_lens):
            raise ValueError("each request must have at least one cached token")

        if query_positions[0] is None:
            query_positions = [
                torch.arange(
                    old_starts[i],
                    old_starts[i] + q_lengths[i],
                    dtype=torch.long,
                    device=query.device,
                )
                for i in range(batch)
            ]
        if not query_is_rotated and self.rotary is not None:
            q_list = self._apply_rope_many(q_list, query_positions)

        key_list, value_list = cache.gather_batch(ids)
        for i, context_len in enumerate(computed_lens):
            if context_len > cache.sequence_length(ids[i]):
                raise ValueError("context_lens exceeds a request's cache length")
            key_list[i] = key_list[i][:context_len]
            value_list[i] = value_list[i][:context_len]
        if self.rotary is not None and cache.keys_rotated is not True:
            key_list = self._apply_rope_many(
                key_list,
                [
                    torch.arange(k.shape[0], dtype=torch.long, device=k.device)
                    for k in key_list
                ],
            )

        outputs, stats = mixed_attention_forward(
            q_list,
            key_list,
            value_list,
            old_starts,
            causal=causal,
            scale=self.scale if scale is None else scale,
        )
        self.last_stats = stats
        if return_list:
            return outputs
        return self._reshape_output(
            outputs,
            layout=layout,
            query=query,
            q_lens=q_lengths,
            heads_first=heads_first,
        )

    attend = forward
    compute = forward


def paged_attention(
    query: torch.Tensor,
    key_cache: Optional[torch.Tensor | PagedKVCache] = None,
    value_cache: Optional[torch.Tensor] = None,
    block_tables=None,
    context_lens=None,
    query_lens=None,
    *,
    request_ids=None,
    cache: Optional[PagedKVCache] = None,
    page_size: Optional[int] = None,
    scale: Optional[float] = None,
    causal: bool = True,
    query_starts=None,
    num_heads: Optional[int] = None,
    head_dim: Optional[int] = None,
) -> torch.Tensor | list[torch.Tensor]:
    """Stateless paged attention.

    ``key_cache``/``value_cache`` are physical page tensors shaped
    ``[num_blocks, page_size, kv_heads, head_dim]``.  Alternatively pass a
    :class:`PagedKVCache` as ``key_cache`` (with ``request_ids``) and omit the
    other cache arguments.
    """

    if isinstance(key_cache, PagedKVCache):
        if cache is not None and cache is not key_cache:
            raise ValueError("two different caches were supplied")
        if request_ids is None and value_cache is not None and not torch.is_tensor(
            value_cache
        ):
            request_ids = value_cache
            value_cache = None
        cache = key_cache
        key_cache = cache.key_pages
        value_cache = cache.value_pages
        if request_ids is None and block_tables is not None:
            request_ids = block_tables
            block_tables = None
        if context_lens is None and request_ids is not None:
            context_lens = [
                cache.sequence_length(rid) for rid in _ids_from(request_ids, len(_as_list(request_ids, "request_ids")), "request_id")
            ]
    if cache is None and value_cache is None:
        raise ValueError("value_cache is required")
    if cache is None and key_cache is None:
        raise ValueError("key_cache is required")
    if value_cache is not None and not torch.is_tensor(value_cache):
        raise TypeError("value_cache must be a tensor")

    if cache is not None:
        if num_heads is None:
            num_heads = int(cache.num_heads)
        if head_dim is None:
            head_dim = int(cache.head_dim)
        heads_first = (
            query.dim() == 4
            and query.shape[-2] != num_heads
            and query.shape[1] == num_heads
        )
        q_tensor, layout = _normalize_sequence_tensor(
            query, heads=num_heads, head_dim=head_dim, name="query"
        )
        if layout == "4d":
            batch = int(q_tensor.shape[0])
            q_lengths = _lengths_from(
                query_lens, batch, batch * int(q_tensor.shape[1]),
                padded_length=int(q_tensor.shape[1]), name="query_lens"
            )
            q_list = [q_tensor[i, : q_lengths[i]] for i in range(batch)]
        else:
            batch = len(_as_list(request_ids, "request_ids")) if request_ids is not None else 1
            q_lengths = _lengths_from(query_lens, batch, int(q_tensor.shape[0]), name="query_lens")
            q_list = _split_flat_tensor(q_tensor, q_lengths, name="query")
        ids = _ids_from(request_ids, len(q_list), "request_id")
        k_list, v_list = cache.gather_batch(ids)
        if context_lens is not None:
            k_lens = [int(v) for v in _as_list(context_lens, "context_lens")]
        else:
            k_lens = [cache.sequence_length(rid) for rid in ids]
        k_list = [key[: k_lens[i]] for i, key in enumerate(k_list)]
        v_list = [value[: k_lens[i]] for i, value in enumerate(v_list)]
    else:
        if not torch.is_tensor(key_cache):
            raise TypeError("key_cache must be a tensor")
        if key_cache.dim() != 4 or value_cache.dim() != 4:
            raise ValueError("physical caches must be [blocks, page, heads, dim]")
        if key_cache.shape != value_cache.shape:
            raise ValueError("key_cache and value_cache shapes disagree")
        if page_size is None:
            page_size = int(key_cache.shape[1])
        if int(key_cache.shape[1]) != int(page_size):
            raise ValueError("page_size disagrees with cache tensor")
        kv_heads = int(key_cache.shape[2])
        inferred_dim = int(key_cache.shape[3])
        if head_dim is None:
            head_dim = inferred_dim
        elif int(head_dim) != inferred_dim:
            raise ValueError("head_dim disagrees with the physical cache")
        if num_heads is None:
            if query.dim() == 4 and query.shape[-2] == kv_heads:
                num_heads = kv_heads
            elif query.dim() == 4 and query.shape[1] == kv_heads:
                num_heads = kv_heads
            else:
                num_heads = int(query.shape[-2])
        heads_first = (
            query.dim() == 4
            and query.shape[-2] != num_heads
            and query.shape[1] == num_heads
        )
        q_tensor, layout = _normalize_sequence_tensor(
            query, heads=num_heads, head_dim=head_dim, name="query"
        )
        if layout == "4d":
            batch = int(q_tensor.shape[0])
            padded_len = int(q_tensor.shape[1])
            q_lengths = _lengths_from(
                query_lens, batch, batch * padded_len,
                padded_length=padded_len, name="query_lens"
            )
            q_list = [q_tensor[i, : q_lengths[i]] for i in range(batch)]
        else:
            batch = len(block_tables) if block_tables is not None else 1
            q_lengths = _lengths_from(query_lens, batch, int(q_tensor.shape[0]), name="query_lens")
            q_list = _split_flat_tensor(q_tensor, q_lengths, name="query")
        if block_tables is None:
            raise ValueError("block_tables are required with physical caches")
        if len(block_tables) != batch:
            raise ValueError("block_tables batch dimension mismatch")
        if context_lens is None:
            raise ValueError("context_lens are required with physical caches")
        k_lens = [int(v) for v in _as_list(context_lens, "context_lens")]
        if len(k_lens) != batch:
            raise ValueError("context_lens batch dimension mismatch")
        k_list, v_list = [], []
        for i in range(batch):
            table = block_tables[i]
            if torch.is_tensor(table):
                table = table.tolist()
            pages = PagedKVCache.pages_for_tokens(k_lens[i], int(page_size))
            ids = torch.as_tensor(
                [int(v) for v in table[:pages]],
                dtype=torch.long,
                device=key_cache.device,
            )
            key = key_cache.index_select(0, ids).reshape(-1, kv_heads, inferred_dim)
            value = value_cache.index_select(0, ids).reshape(-1, kv_heads, inferred_dim)
            k_list.append(key[: k_lens[i]])
            v_list.append(value[: k_lens[i]])

    starts = query_starts
    if starts is None:
        starts = [int(k_len) - int(q.shape[0]) for q, k_len in zip(q_list, k_lens)]
    else:
        starts = [int(v) for v in _as_list(starts, "query_starts")]
        if len(starts) != len(q_list):
            raise ValueError("query_starts batch dimension mismatch")
    outputs, _ = mixed_attention_forward(
        q_list, k_list, v_list, starts, causal=causal, scale=scale
    )
    if isinstance(query, (list, tuple)):
        return outputs
    if query.dim() == 4:
        if heads_first:
            sequence_capacity = int(query.shape[2])
            result_shape = (
                len(outputs),
                sequence_capacity,
                int(query.shape[1]),
                int(query.shape[3]),
            )
        else:
            sequence_capacity = int(query.shape[1])
            result_shape = (
                len(outputs),
                sequence_capacity,
                int(query.shape[2]),
                int(query.shape[3]),
            )
        if sequence_capacity == max(q_lengths):
            result = torch.stack(outputs, dim=0)
            return result.transpose(1, 2) if heads_first else result
        result = query.new_zeros(result_shape)
        for i, (output, length) in enumerate(zip(outputs, q_lengths)):
            result[i, :length].copy_(output)
        return result.transpose(1, 2) if heads_first else result
    return outputs[0] if len(outputs) == 1 else torch.cat(outputs, dim=0)


mixed_batch_attention = paged_attention
mixed_attention = mixed_attention_forward
paged_attention_forward = paged_attention
paged_mha = paged_attention
PagedMHAttention = PagedAttention

