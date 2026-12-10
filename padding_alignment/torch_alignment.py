"""PyTorch implementation of padding-safe batch decoder alignment.

The hot prefill path gathers only valid tokens into a packed tensor.  Linear
and normalization operations run on one large token matrix, while attention
runs exact causal segments corresponding to the original sequences.  Padding
slots are never gathered, projected, normalized as part of a segment, or stored
in the KV cache.  A dense padded causal-plus-key mask helper is also provided
for hosts that prefer one batched padded attention kernel.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Sequence

import torch
from torch import nn

from .planning import PaddingPlan, build_padding_plan


@dataclass
class TorchPaddingPlan:
    plan: PaddingPlan
    input_ids: torch.Tensor
    attention_mask: torch.Tensor
    position_ids: torch.Tensor
    lengths: torch.Tensor
    offsets: torch.Tensor
    segment_starts: torch.Tensor
    last_columns: torch.Tensor
    packed_ids: torch.Tensor
    packed_positions: torch.Tensor

    def to(self, device: torch.device | str) -> "TorchPaddingPlan":
        return TorchPaddingPlan(
            plan=self.plan,
            input_ids=self.input_ids.to(device),
            attention_mask=self.attention_mask.to(device),
            position_ids=self.position_ids.to(device),
            lengths=self.lengths.to(device),
            offsets=self.offsets.to(device),
            segment_starts=self.segment_starts.to(device),
            last_columns=self.last_columns.to(device),
            packed_ids=self.packed_ids.to(device),
            packed_positions=self.packed_positions.to(device),
        )

    @property
    def device(self) -> torch.device:
        return self.input_ids.device


def build_torch_plan(
    plan: PaddingPlan, device: torch.device | str | None = None
) -> TorchPaddingPlan:
    if device is None:
        device = torch.device("cpu")
    mask = torch.tensor(plan.attention_mask, dtype=torch.bool, device=device)
    return TorchPaddingPlan(
        plan=plan,
        input_ids=torch.tensor(plan.padded_ids, dtype=torch.long, device=device),
        attention_mask=mask,
        position_ids=torch.tensor(plan.position_ids, dtype=torch.long, device=device),
        lengths=torch.tensor(plan.lengths, dtype=torch.long, device=device),
        offsets=torch.tensor(plan.offsets, dtype=torch.long, device=device),
        segment_starts=torch.tensor(
            plan.segment_starts, dtype=torch.long, device=device
        ),
        last_columns=torch.tensor(
            plan.last_columns, dtype=torch.long, device=device
        ),
        packed_ids=torch.tensor(plan.packed_ids, dtype=torch.long, device=device),
        packed_positions=torch.tensor(
            plan.packed_positions, dtype=torch.long, device=device
        ),
    )


def build_segment_allowed_mask(
    segment_starts: Sequence[int] | torch.Tensor,
    lengths: Sequence[int] | torch.Tensor,
    total_tokens: int,
    device: torch.device | str | None = None,
) -> torch.Tensor:
    starts = (
        segment_starts.tolist()
        if isinstance(segment_starts, torch.Tensor)
        else tuple(segment_starts)
    )
    length_values = (
        lengths.tolist() if isinstance(lengths, torch.Tensor) else tuple(lengths)
    )
    allowed = torch.zeros(
        (total_tokens, total_tokens), dtype=torch.bool, device=device
    )
    for start, length in zip(starts, length_values):
        start = int(start)
        length = int(length)
        causal = torch.tril(
            torch.ones((length, length), dtype=torch.bool, device=device)
        )
        allowed[start : start + length, start : start + length] = causal
    return allowed


def pad_sequences(
    sequences: Sequence[Sequence[int]],
    pad_token_id: int = 0,
    padding_side: str | Sequence[str] = "left",
    device: torch.device | str | None = None,
) -> TorchPaddingPlan:
    """Create a TorchPaddingPlan directly from variable-length prompts."""
    plan = build_padding_plan(
        sequences, pad_token_id=pad_token_id, padding_side=padding_side
    )
    return build_torch_plan(plan, device=device)


def additive_mask_from_allowed(
    allowed: torch.Tensor, dtype: torch.dtype
) -> torch.Tensor:
    bias = torch.zeros(allowed.shape, dtype=dtype, device=allowed.device)
    bias.masked_fill_(~allowed, torch.finfo(dtype).min)
    return bias


def build_padded_prefill_bias(
    attention_mask: torch.Tensor, dtype: torch.dtype
) -> torch.Tensor:
    """Build ``[B, 1, L, L]`` causal-plus-padding additive bias.

    Valid tokens occupy one contiguous segment per row for either padding
    side.  Column-wise causality plus the key padding mask therefore gives
    each valid query exactly its own unpadded causal history.
    """
    batch_size, length = attention_mask.shape
    causal = torch.tril(
        torch.ones((length, length), dtype=torch.bool, device=attention_mask.device)
    )
    allowed = attention_mask[:, None, None, :] & causal[None, None, :, :]
    bias = torch.zeros(
        (batch_size, 1, length, length),
        dtype=dtype,
        device=attention_mask.device,
    )
    bias.masked_fill_(~allowed, torch.finfo(dtype).min)
    return bias


def rotate_half(x: torch.Tensor) -> torch.Tensor:
    half = x.shape[-1] // 2
    return torch.cat((-x[..., half:], x[..., :half]), dim=-1)


def build_rope_cache(
    head_dim: int,
    max_position: int,
    base: float = 10000.0,
    device: torch.device | str | None = None,
    dtype: torch.dtype = torch.float32,
) -> tuple[torch.Tensor, torch.Tensor]:
    if head_dim % 2 != 0:
        raise ValueError(f"RoPE head dimension must be even, got {head_dim}")
    inv_frequency = 1.0 / (
        base
        ** (
            torch.arange(
                0, head_dim, 2, device=device, dtype=torch.float64
            )
            / head_dim
        )
    )
    positions = torch.arange(max_position, device=device, dtype=torch.float64)
    frequencies = torch.outer(positions, inv_frequency)
    embeddings = torch.cat((frequencies, frequencies), dim=-1)
    return embeddings.cos().to(dtype), embeddings.sin().to(dtype)


def apply_rotary(
    x: torch.Tensor, cos: torch.Tensor, sin: torch.Tensor
) -> torch.Tensor:
    cos = cos.to(dtype=x.dtype)
    sin = sin.to(dtype=x.dtype)
    return x * cos + rotate_half(x) * sin


class RotaryEmbedding(nn.Module):
    """Rotary embedding with per-token local position IDs."""

    def __init__(
        self,
        head_dim: int,
        max_position: int = 4096,
        base: float = 10000.0,
        dtype: torch.dtype | None = None,
    ) -> None:
        super().__init__()
        self.head_dim = head_dim
        self.base = base
        self.max_position = max_position
        cache_dtype = dtype if dtype is not None else torch.get_default_dtype()
        cos, sin = build_rope_cache(
            head_dim, max_position, base, dtype=cache_dtype
        )
        self.register_buffer("cos_cached", cos, persistent=False)
        self.register_buffer("sin_cached", sin, persistent=False)

    def _extend_cache(self, required_position: int) -> None:
        new_size = max(required_position + 1, self.cos_cached.shape[0] * 2)
        cos, sin = build_rope_cache(
            self.head_dim,
            new_size,
            self.base,
            device=self.cos_cached.device,
            dtype=self.cos_cached.dtype,
        )
        self.register_buffer("cos_cached", cos, persistent=False)
        self.register_buffer("sin_cached", sin, persistent=False)

    def forward(
        self, x: torch.Tensor, position_ids: torch.Tensor
    ) -> torch.Tensor:
        if position_ids.numel():
            max_position = int(position_ids.max().item())
            if max_position >= self.cos_cached.shape[0]:
                self._extend_cache(max_position)

        cos = self.cos_cached[position_ids]
        sin = self.sin_cached[position_ids]
        while cos.ndim < x.ndim:
            cos = cos.unsqueeze(-2)
            sin = sin.unsqueeze(-2)
        if cos.ndim != x.ndim:
            raise ValueError(
                "RoPE could not broadcast position embeddings to x; "
                f"got x.shape={tuple(x.shape)}, positions.shape={tuple(position_ids.shape)}, "
                f"cos.shape={tuple(cos.shape)}"
            )
        return apply_rotary(x, cos, sin)


def attention_core(
    query: torch.Tensor,
    key: torch.Tensor,
    value: torch.Tensor,
    bias: torch.Tensor | None = None,
    scale: float | None = None,
) -> tuple[torch.Tensor, torch.Tensor]:
    if scale is None:
        scale = query.shape[-1] ** -0.5
    scores = torch.matmul(query, key.transpose(-1, -2)) * scale
    if bias is not None:
        scores = scores + bias
    probabilities = torch.softmax(scores, dim=-1)
    return torch.matmul(probabilities, value), probabilities


def packed_segment_attention(
    query: torch.Tensor,
    key: torch.Tensor,
    value: torch.Tensor,
    segment_bias: torch.Tensor,
) -> torch.Tensor:
    """Attention for packed ``[total_tokens, heads, head_dim]`` tensors."""
    query_batch = query.permute(1, 0, 2).unsqueeze(0)
    key_batch = key.permute(1, 0, 2).unsqueeze(0)
    value_batch = value.permute(1, 0, 2).unsqueeze(0)
    output, _ = attention_core(query_batch, key_batch, value_batch, segment_bias)
    return output.squeeze(0).permute(1, 0, 2)


def causal_bias(
    length: int, dtype: torch.dtype, device: torch.device | str | None = None
) -> torch.Tensor:
    allowed = torch.tril(
        torch.ones((length, length), dtype=torch.bool, device=device)
    )
    return additive_mask_from_allowed(allowed, dtype)


def segment_loop_attention(
    query: torch.Tensor,
    key: torch.Tensor,
    value: torch.Tensor,
    segment_starts: Sequence[int] | torch.Tensor,
    lengths: Sequence[int] | torch.Tensor,
) -> torch.Tensor:
    """Run exact causal attention for each packed segment without padding."""
    starts = (
        segment_starts.tolist()
        if isinstance(segment_starts, torch.Tensor)
        else tuple(segment_starts)
    )
    length_values = (
        lengths.tolist() if isinstance(lengths, torch.Tensor) else tuple(lengths)
    )
    outputs = []
    for start, length in zip(starts, length_values):
        start = int(start)
        length = int(length)
        end = start + length
        bias = causal_bias(length, query.dtype, query.device)
        query_segment = query[start:end].permute(1, 0, 2).unsqueeze(0)
        key_segment = key[start:end].permute(1, 0, 2).unsqueeze(0)
        value_segment = value[start:end].permute(1, 0, 2).unsqueeze(0)
        output, _ = attention_core(
            query_segment, key_segment, value_segment, bias=bias
        )
        outputs.append(output.squeeze(0).permute(1, 0, 2))
    return torch.cat(outputs, dim=0)


class KVCache:
    """Compact per-row KV cache with independent valid lengths."""

    def __init__(
        self,
        batch_size: int,
        num_heads: int,
        head_dim: int,
        capacity: int,
        num_layers: int,
        device: torch.device | str | None = None,
        dtype: torch.dtype = torch.float32,
    ) -> None:
        self.batch_size = batch_size
        self.num_heads = num_heads
        self.head_dim = head_dim
        self.num_layers = num_layers
        self.capacity = int(capacity)
        self.device = torch.device(device) if device is not None else torch.device("cpu")
        self.lengths = torch.zeros(
            batch_size, dtype=torch.long, device=self.device
        )
        self.key_cache = [
            torch.zeros(
                batch_size,
                num_heads,
                self.capacity,
                head_dim,
                device=self.device,
                dtype=dtype,
            )
            for _ in range(num_layers)
        ]
        self.value_cache = [
            torch.zeros(
                batch_size,
                num_heads,
                self.capacity,
                head_dim,
                device=self.device,
                dtype=dtype,
            )
            for _ in range(num_layers)
        ]

    def _expand(self, required_capacity: int) -> None:
        if required_capacity <= self.capacity:
            return
        new_capacity = max(required_capacity, self.capacity * 2)
        extra = new_capacity - self.capacity
        for layer_index in range(self.num_layers):
            key_extra = torch.zeros(
                self.batch_size,
                self.num_heads,
                extra,
                self.head_dim,
                device=self.device,
                dtype=self.key_cache[layer_index].dtype,
            )
            value_extra = torch.zeros_like(key_extra)
            self.key_cache[layer_index] = torch.cat(
                [self.key_cache[layer_index], key_extra], dim=2
            )
            self.value_cache[layer_index] = torch.cat(
                [self.value_cache[layer_index], value_extra], dim=2
            )
        self.capacity = new_capacity

    def store_prefill(
        self,
        layer_index: int,
        keys: torch.Tensor,
        values: torch.Tensor,
        segment_starts: Sequence[int] | torch.Tensor,
        lengths: Sequence[int] | torch.Tensor,
    ) -> None:
        starts = (
            segment_starts.tolist()
            if isinstance(segment_starts, torch.Tensor)
            else tuple(segment_starts)
        )
        length_values = (
            lengths.tolist() if isinstance(lengths, torch.Tensor) else tuple(lengths)
        )
        self._expand(max(length_values) if length_values else 0)
        for row, (start, length) in enumerate(zip(starts, length_values)):
            start = int(start)
            length = int(length)
            self.key_cache[layer_index][row, :, :length, :] = (
                keys[start : start + length].transpose(0, 1)
            )
            self.value_cache[layer_index][row, :, :length, :] = (
                values[start : start + length].transpose(0, 1)
            )
        self.lengths = torch.tensor(
            [int(length) for length in length_values],
            dtype=torch.long,
            device=self.device,
        )

    def append_decode(
        self, layer_index: int, keys: torch.Tensor, values: torch.Tensor
    ) -> None:
        required = int(self.lengths.max().item()) + 1
        self._expand(required)
        batch = self.batch_size
        index = self.lengths.view(batch, 1, 1, 1).expand(
            batch, self.num_heads, 1, self.head_dim
        )
        self.key_cache[layer_index].scatter_(
            dim=2, index=index, src=keys.unsqueeze(2)
        )
        self.value_cache[layer_index].scatter_(
            dim=2, index=index, src=values.unsqueeze(2)
        )

    def advance(self) -> None:
        self.lengths.add_(1)

    def valid_mask(self, include_pending: bool = False) -> torch.Tensor:
        effective_lengths = self.lengths + (1 if include_pending else 0)
        columns = torch.arange(
            self.capacity, device=self.device, dtype=torch.long
        )
        return columns.unsqueeze(0) < effective_lengths.unsqueeze(1)


class AlignedDecoderLayer(nn.Module):
    def __init__(
        self,
        d_model: int,
        num_heads: int,
        d_ff: int | None = None,
        eps: float = 1e-5,
        rope_base: float = 10000.0,
        max_position: int = 4096,
        activation: str = "gelu",
        bias: bool = True,
    ) -> None:
        super().__init__()
        if d_model % num_heads != 0:
            raise ValueError("d_model must be divisible by num_heads")
        self.d_model = d_model
        self.num_heads = num_heads
        self.head_dim = d_model // num_heads
        self.d_ff = d_ff or 4 * d_model

        self.input_layernorm = nn.LayerNorm(d_model, eps=eps)
        self.q_proj = nn.Linear(d_model, d_model, bias=bias)
        self.k_proj = nn.Linear(d_model, d_model, bias=bias)
        self.v_proj = nn.Linear(d_model, d_model, bias=bias)
        self.o_proj = nn.Linear(d_model, d_model, bias=bias)
        self.post_attention_layernorm = nn.LayerNorm(d_model, eps=eps)
        self.fc1 = nn.Linear(d_model, self.d_ff, bias=bias)
        self.fc2 = nn.Linear(self.d_ff, d_model, bias=bias)
        if activation == "gelu":
            self.activation = nn.GELU()
        elif activation == "silu":
            self.activation = nn.SiLU()
        else:
            raise ValueError(f"Unsupported activation: {activation}")
        self.rope = RotaryEmbedding(
            self.head_dim, max_position=max_position, base=rope_base
        )

    def _project_qkv(
        self, hidden: torch.Tensor
    ) -> tuple[torch.Tensor, torch.Tensor, torch.Tensor]:
        token_count = hidden.shape[0]
        query = self.q_proj(hidden).view(
            token_count, self.num_heads, self.head_dim
        )
        key = self.k_proj(hidden).view(
            token_count, self.num_heads, self.head_dim
        )
        value = self.v_proj(hidden).view(
            token_count, self.num_heads, self.head_dim
        )
        return query, key, value

    def _mlp(self, hidden: torch.Tensor) -> torch.Tensor:
        return self.fc2(self.activation(self.fc1(self.post_attention_layernorm(hidden))))

    def forward_packed(
        self,
        hidden: torch.Tensor,
        positions: torch.Tensor,
        segment_bias: torch.Tensor | None,
        segment_starts: Sequence[int] | torch.Tensor,
        lengths: Sequence[int] | torch.Tensor,
        cache: KVCache | None = None,
        layer_index: int | None = None,
        return_rope: bool = False,
        segment_loop: bool = False,
        padded_mask: torch.Tensor | None = None,
        padded_bias: torch.Tensor | None = None,
    ) -> tuple[torch.Tensor, torch.Tensor | None, torch.Tensor | None]:
        residual = hidden
        normalized = self.input_layernorm(hidden)
        query, key, value = self._project_qkv(normalized)
        query = self.rope(query, positions)
        key = self.rope(key, positions)

        if cache is not None:
            if layer_index is None:
                raise ValueError("layer_index is required when a cache is used")
            cache.store_prefill(
                layer_index,
                key,
                value,
                segment_starts=segment_starts,
                lengths=lengths,
            )

        if segment_loop:
            attention_output = segment_loop_attention(
                query, key, value, segment_starts, lengths
            )
            attention_output = attention_output.reshape(hidden.shape[0], self.d_model)
        elif padded_mask is not None:
            if padded_bias is None:
                raise ValueError("padded_bias is required with padded_mask")
            batch_size, padded_length = padded_mask.shape
            query_padded = query.new_zeros(
                (batch_size, padded_length, self.num_heads, self.head_dim)
            )
            key_padded = key.new_zeros_like(query_padded)
            value_padded = value.new_zeros_like(query_padded)
            query_padded[padded_mask] = query
            key_padded[padded_mask] = key
            value_padded[padded_mask] = value

            query_batch = query_padded.permute(0, 2, 1, 3)
            key_batch = key_padded.permute(0, 2, 1, 3)
            value_batch = value_padded.permute(0, 2, 1, 3)
            attention_padded, _ = attention_core(
                query_batch, key_batch, value_batch, padded_bias
            )
            attention_padded = attention_padded.permute(0, 2, 1, 3).reshape(
                batch_size, padded_length, self.d_model
            )
            attention_output = attention_padded[padded_mask]
        else:
            if segment_bias is None:
                raise ValueError("segment_bias is required for packed attention")
            attention_output = packed_segment_attention(
                query, key, value, segment_bias
            )
            attention_output = attention_output.reshape(hidden.shape[0], self.d_model)
        hidden = residual + self.o_proj(attention_output)
        hidden = hidden + self._mlp(hidden)

        rope_query = query if return_rope else None
        rope_key = key if return_rope else None
        return hidden, rope_query, rope_key

    def forward_decode(
        self,
        hidden: torch.Tensor,
        positions: torch.Tensor,
        cache: KVCache,
        layer_index: int,
        return_rope: bool = False,
    ) -> tuple[torch.Tensor, torch.Tensor | None, torch.Tensor | None]:
        batch_size = hidden.shape[0]
        residual = hidden
        normalized = self.input_layernorm(hidden)
        query, key, value = self._project_qkv(normalized)
        query = self.rope(query, positions)
        key = self.rope(key, positions)

        cache.append_decode(layer_index, key, value)
        valid_mask = cache.valid_mask(include_pending=True)
        bias = torch.zeros(
            batch_size,
            1,
            1,
            cache.capacity,
            device=hidden.device,
            dtype=hidden.dtype,
        )
        bias.masked_fill_(
            ~valid_mask.unsqueeze(1).unsqueeze(2), torch.finfo(hidden.dtype).min
        )

        query4 = query.unsqueeze(2)
        key4 = cache.key_cache[layer_index]
        value4 = cache.value_cache[layer_index]
        attention_output, _ = attention_core(query4, key4, value4, bias=bias)
        attention_output = attention_output.squeeze(2).reshape(
            batch_size, self.d_model
        )

        hidden = residual + self.o_proj(attention_output)
        hidden = hidden + self._mlp(hidden)
        rope_query = query if return_rope else None
        rope_key = key if return_rope else None
        return hidden, rope_query, rope_key


@dataclass
class PackedDecoderOutput:
    hidden_states: torch.Tensor
    logits: torch.Tensor | None
    rope_query: list[torch.Tensor]
    rope_key: list[torch.Tensor]
    layer_hidden_states: list[torch.Tensor]


class AlignedDecoderModel(nn.Module):
    def __init__(
        self,
        vocab_size: int | None = None,
        d_model: int = 64,
        num_layers: int = 2,
        num_heads: int = 4,
        d_ff: int | None = None,
        max_position: int = 4096,
        pad_token_id: int = 0,
        eps: float = 1e-5,
        rope_base: float = 10000.0,
        activation: str = "gelu",
    ) -> None:
        super().__init__()
        self.vocab_size = vocab_size
        self.d_model = d_model
        self.num_layers = num_layers
        self.num_heads = num_heads
        self.head_dim = d_model // num_heads
        self.pad_token_id = pad_token_id

        if vocab_size is not None:
            self.embed_tokens = nn.Embedding(
                vocab_size, d_model, padding_idx=pad_token_id
            )
        else:
            self.embed_tokens = None

        self.layers = nn.ModuleList(
            [
                AlignedDecoderLayer(
                    d_model=d_model,
                    num_heads=num_heads,
                    d_ff=d_ff,
                    eps=eps,
                    rope_base=rope_base,
                    max_position=max_position,
                    activation=activation,
                )
                for _ in range(num_layers)
            ]
        )
        self.final_layernorm = nn.LayerNorm(d_model, eps=eps)
        self.lm_head = (
            nn.Linear(d_model, vocab_size, bias=False)
            if vocab_size is not None
            else None
        )

    @property
    def device(self) -> torch.device:
        return next(self.parameters()).device

    @property
    def dtype(self) -> torch.dtype:
        return next(self.parameters()).dtype

    def embed(self, token_ids: torch.Tensor) -> torch.Tensor:
        if self.embed_tokens is None:
            raise RuntimeError("Model was constructed without an embedding table")
        return self.embed_tokens(token_ids)

    def forward(
        self,
        sequences: Sequence[Sequence[int]] | PaddingPlan | TorchPaddingPlan,
        padding_side: str | Sequence[str] = "left",
        **kwargs: object,
    ) -> AlignedBatchResult:
        return forward_batch(
            self, sequences, padding_side=padding_side, **kwargs  # type: ignore[arg-type]
        )

    def forward_packed(
        self,
        packed_ids: torch.Tensor | None = None,
        hidden_states: torch.Tensor | None = None,
        positions: torch.Tensor | None = None,
        segment_starts: Sequence[int] | torch.Tensor | None = None,
        lengths: Sequence[int] | torch.Tensor | None = None,
        segment_bias: torch.Tensor | None = None,
        cache: KVCache | None = None,
        return_rope: bool = False,
        return_layer_hidden: bool = True,
        segment_loop: bool = False,
        padded_mask: torch.Tensor | None = None,
        padded_bias: torch.Tensor | None = None,
    ) -> PackedDecoderOutput:
        if hidden_states is None:
            if packed_ids is None:
                raise ValueError("Either packed_ids or hidden_states is required")
            hidden_states = self.embed(packed_ids)

        total_tokens = hidden_states.shape[0]
        if positions is None:
            if lengths is None:
                raise ValueError("positions or lengths is required")
            length_values = (
                lengths.tolist() if isinstance(lengths, torch.Tensor) else lengths
            )
            positions = torch.cat(
                [
                    torch.arange(int(length), device=hidden_states.device)
                    for length in length_values
                ]
            )

        if segment_bias is None and padded_mask is None:
            if segment_starts is None or lengths is None:
                raise ValueError("segment_bias or segment_starts/lengths is required")
            allowed = build_segment_allowed_mask(
                segment_starts, lengths, total_tokens, hidden_states.device
            )
            segment_bias = additive_mask_from_allowed(allowed, hidden_states.dtype)

        rope_query: list[torch.Tensor] = []
        rope_key: list[torch.Tensor] = []
        layer_hidden_states: list[torch.Tensor] = []
        for layer_index, layer in enumerate(self.layers):
            hidden_states, query_rot, key_rot = layer.forward_packed(
                hidden_states,
                positions,
                segment_bias,
                segment_starts=segment_starts
                if segment_starts is not None
                else [],
                lengths=lengths if lengths is not None else [],
                cache=cache,
                layer_index=layer_index if cache is not None else None,
                return_rope=return_rope,
                padded_mask=padded_mask,
                padded_bias=padded_bias,
                segment_loop=segment_loop,
            )
            if return_rope:
                assert query_rot is not None and key_rot is not None
                rope_query.append(query_rot)
                rope_key.append(key_rot)
            if return_layer_hidden:
                layer_hidden_states.append(hidden_states)

        hidden_states = self.final_layernorm(hidden_states)
        logits = self.lm_head(hidden_states) if self.lm_head is not None else None
        return PackedDecoderOutput(
            hidden_states=hidden_states,
            logits=logits,
            rope_query=rope_query,
            rope_key=rope_key,
            layer_hidden_states=layer_hidden_states,
        )


@dataclass
class AlignedBatchResult:
    plan: TorchPaddingPlan
    hidden_states: torch.Tensor
    logits: torch.Tensor | None
    rope_query: list[torch.Tensor]
    rope_key: list[torch.Tensor]
    layer_hidden_states: list[torch.Tensor]
    packed_output: PackedDecoderOutput
    last_hidden_states: torch.Tensor
    last_logits: torch.Tensor | None
    next_token_ids: torch.Tensor | None
    cache: KVCache | None
    segment_bias: torch.Tensor | None


@dataclass
class SingleSequenceResult:
    hidden_states: torch.Tensor
    logits: torch.Tensor | None
    rope_query: list[torch.Tensor]
    rope_key: list[torch.Tensor]
    layer_hidden_states: list[torch.Tensor]
    last_hidden_states: torch.Tensor
    last_logits: torch.Tensor | None
    next_token_id: torch.Tensor | None
    cache: KVCache | None


@dataclass
class DecodeStepResult:
    hidden_states: torch.Tensor
    logits: torch.Tensor | None
    next_token_ids: torch.Tensor
    positions: torch.Tensor
    rope_query: list[torch.Tensor]
    rope_key: list[torch.Tensor]
    cache: KVCache


def _scatter_valid_tokens(
    packed: torch.Tensor, mask: torch.Tensor, padded_shape: tuple[int, ...]
) -> torch.Tensor:
    padded = packed.new_zeros(padded_shape)
    padded[mask] = packed
    return padded


def forward_batch(
    model: AlignedDecoderModel,
    sequences: Sequence[Sequence[int]] | PaddingPlan | TorchPaddingPlan,
    padding_side: str | Sequence[str] = "left",
    pad_token_id: int | None = None,
    use_cache: bool = True,
    return_rope: bool = True,
    return_layer_hidden: bool = True,
) -> AlignedBatchResult:
    if isinstance(sequences, TorchPaddingPlan):
        torch_plan = sequences.to(model.device)
        padding_plan = torch_plan.plan
    elif isinstance(sequences, PaddingPlan):
        padding_plan = sequences
        torch_plan = build_torch_plan(padding_plan, model.device)
    else:
        effective_pad = (
            model.pad_token_id if pad_token_id is None else int(pad_token_id)
        )
        padding_plan = build_padding_plan(
            sequences, pad_token_id=effective_pad, padding_side=padding_side
        )
        torch_plan = build_torch_plan(padding_plan, model.device)

    batch_size = padding_plan.batch_size
    max_length = padding_plan.max_length
    cache = (
        KVCache(
            batch_size=batch_size,
            num_heads=model.num_heads,
            head_dim=model.head_dim,
            capacity=max_length,
            num_layers=model.num_layers,
            device=model.device,
            dtype=model.dtype,
        )
        if use_cache
        else None
    )
    packed_output = model.forward_packed(
        packed_ids=torch_plan.packed_ids,
        positions=torch_plan.packed_positions,
        segment_starts=padding_plan.segment_starts,
        lengths=padding_plan.lengths,
        segment_bias=None,
        segment_loop=True,
        cache=cache,
        return_rope=return_rope,
        return_layer_hidden=return_layer_hidden,
    )

    hidden_states = _scatter_valid_tokens(
        packed_output.hidden_states,
        torch_plan.attention_mask,
        (batch_size, max_length, model.d_model),
    )
    logits = None
    if packed_output.logits is not None:
        logits = _scatter_valid_tokens(
            packed_output.logits,
            torch_plan.attention_mask,
            (batch_size, max_length, model.vocab_size),
        )

    rope_query: list[torch.Tensor] = []
    rope_key: list[torch.Tensor] = []
    for query_rot in packed_output.rope_query:
        rope_query.append(
            _scatter_valid_tokens(
                query_rot,
                torch_plan.attention_mask,
                (batch_size, max_length, model.num_heads, model.head_dim),
            )
        )
    for key_rot in packed_output.rope_key:
        rope_key.append(
            _scatter_valid_tokens(
                key_rot,
                torch_plan.attention_mask,
                (batch_size, max_length, model.num_heads, model.head_dim),
            )
        )
    layer_hidden_states = (
        [
            _scatter_valid_tokens(
                layer_hidden,
                torch_plan.attention_mask,
                (batch_size, max_length, model.d_model),
            )
            for layer_hidden in packed_output.layer_hidden_states
        ]
        if return_layer_hidden
        else []
    )

    segment_ends = torch_plan.segment_starts + torch_plan.lengths - 1
    last_hidden = packed_output.hidden_states[segment_ends]
    last_logits = (
        packed_output.logits[segment_ends]
        if packed_output.logits is not None
        else None
    )
    next_token_ids = last_logits.argmax(dim=-1) if last_logits is not None else None

    return AlignedBatchResult(
        plan=torch_plan,
        hidden_states=hidden_states,
        logits=logits,
        rope_query=rope_query,
        rope_key=rope_key,
        layer_hidden_states=layer_hidden_states,
        packed_output=packed_output,
        last_hidden_states=last_hidden,
        last_logits=last_logits,
        next_token_ids=next_token_ids,
        cache=cache,
        segment_bias=None,
    )


def single_sequence_forward(
    model: AlignedDecoderModel,
    sequence: Sequence[int] | torch.Tensor,
    use_cache: bool = False,
    return_rope: bool = True,
    return_layer_hidden: bool = True,
) -> SingleSequenceResult:
    if hasattr(sequence, "tolist"):
        sequence = sequence.tolist()
    token_ids = torch.tensor(
        [int(token) for token in sequence], dtype=torch.long, device=model.device
    )
    length = token_ids.numel()
    positions = torch.arange(length, device=model.device, dtype=torch.long)
    starts = torch.tensor([0], dtype=torch.long, device=model.device)
    lengths = torch.tensor([length], dtype=torch.long, device=model.device)
    cache = (
        KVCache(
            batch_size=1,
            num_heads=model.num_heads,
            head_dim=model.head_dim,
            capacity=length,
            num_layers=model.num_layers,
            device=model.device,
            dtype=model.dtype,
        )
        if use_cache
        else None
    )
    packed_output = model.forward_packed(
        packed_ids=token_ids,
        positions=positions,
        segment_starts=starts,
        lengths=lengths,
        segment_bias=None,
        segment_loop=True,
        cache=cache,
        return_rope=return_rope,
        return_layer_hidden=return_layer_hidden,
    )

    hidden_states = packed_output.hidden_states.unsqueeze(0)
    logits = (
        packed_output.logits.unsqueeze(0)
        if packed_output.logits is not None
        else None
    )
    rope_query = [item.unsqueeze(0) for item in packed_output.rope_query]
    rope_key = [item.unsqueeze(0) for item in packed_output.rope_key]
    layer_hidden_states = (
        [item.unsqueeze(0) for item in packed_output.layer_hidden_states]
        if return_layer_hidden
        else []
    )
    last_hidden = packed_output.hidden_states[-1 :]
    last_logits = (
        packed_output.logits[-1:] if packed_output.logits is not None else None
    )
    next_token_id = (
        last_logits.argmax(dim=-1).squeeze(0)
        if last_logits is not None
        else None
    )
    return SingleSequenceResult(
        hidden_states=hidden_states,
        logits=logits,
        rope_query=rope_query,
        rope_key=rope_key,
        layer_hidden_states=layer_hidden_states,
        last_hidden_states=last_hidden,
        last_logits=last_logits,
        next_token_id=next_token_id,
        cache=cache,
    )


def decode_step(
    model: AlignedDecoderModel,
    result: AlignedBatchResult | SingleSequenceResult,
    next_token_ids: Sequence[int] | torch.Tensor,
    return_rope: bool = True,
) -> DecodeStepResult:
    cache = result.cache
    if cache is None:
        raise RuntimeError("Prefill result has no KV cache; rerun with use_cache=True")
    if hasattr(next_token_ids, "tolist"):
        next_token_ids = next_token_ids.tolist()
    token_ids = torch.tensor(
        [int(token) for token in next_token_ids],
        dtype=torch.long,
        device=model.device,
    ).reshape(-1)
    if token_ids.numel() != cache.batch_size:
        raise ValueError(
            f"Expected {cache.batch_size} decode token IDs, got {token_ids.numel()}"
        )

    positions = cache.lengths.clone()
    hidden_states = model.embed(token_ids)
    rope_query: list[torch.Tensor] = []
    rope_key: list[torch.Tensor] = []
    for layer_index, layer in enumerate(model.layers):
        hidden_states, query_rot, key_rot = layer.forward_decode(
            hidden_states,
            positions,
            cache,
            layer_index,
            return_rope=return_rope,
        )
        if return_rope:
            assert query_rot is not None and key_rot is not None
            rope_query.append(query_rot)
            rope_key.append(key_rot)

    cache.advance()
    hidden_states = model.final_layernorm(hidden_states)
    logits = model.lm_head(hidden_states) if model.lm_head is not None else None
    next_ids = logits.argmax(dim=-1) if logits is not None else None
    if next_ids is None:
        raise RuntimeError("Model has no language-model head")
    return DecodeStepResult(
        hidden_states=hidden_states,
        logits=logits,
        next_token_ids=next_ids,
        positions=positions,
        rope_query=rope_query,
        rope_key=rope_key,
        cache=cache,
    )


@torch.inference_mode()
def generate_batch(
    model: AlignedDecoderModel,
    prompts: Sequence[Sequence[int]],
    max_new_tokens: int = 4,
    padding_side: str | Sequence[str] = "left",
    pad_token_id: int | None = None,
) -> tuple[list[list[int]], AlignedBatchResult, list[DecodeStepResult]]:
    prefill = forward_batch(
        model,
        prompts,
        padding_side=padding_side,
        pad_token_id=pad_token_id,
        use_cache=True,
        return_rope=False,
    )
    generated = [[] for _ in range(prefill.plan.batch_size)]
    current_ids = prefill.next_token_ids
    if current_ids is None:
        raise RuntimeError("Model has no language-model head")
    decode_history: list[DecodeStepResult] = []
    for _ in range(max_new_tokens):
        step_result = decode_step(model, prefill, current_ids)
        decode_history.append(step_result)
        tokens = step_result.next_token_ids.tolist()
        for row, token in enumerate(tokens):
            generated[row].append(int(token))
        current_ids = step_result.next_token_ids
    return generated, prefill, decode_history


class AlignedInferenceHost:
    """Small stateful-facing facade for prefill and incremental decoding."""

    def __init__(self, model: AlignedDecoderModel) -> None:
        self.model = model

    def prefill(
        self,
        prompts: Sequence[Sequence[int]],
        padding_side: str | Sequence[str] = "left",
        **kwargs: object,
    ) -> AlignedBatchResult:
        return forward_batch(
            self.model,
            prompts,
            padding_side=padding_side,
            **kwargs,  # type: ignore[arg-type]
        )

    def reference_single(
        self, sequence: Sequence[int], **kwargs: object
    ) -> SingleSequenceResult:
        return single_sequence_forward(self.model, sequence, **kwargs)  # type: ignore[arg-type]

    def decode(
        self,
        result: AlignedBatchResult | SingleSequenceResult,
        next_token_ids: Sequence[int] | torch.Tensor,
        **kwargs: object,
    ) -> DecodeStepResult:
        return decode_step(
            self.model, result, next_token_ids, **kwargs  # type: ignore[arg-type]
        )

    def generate(
        self,
        prompts: Sequence[Sequence[int]],
        max_new_tokens: int = 4,
        padding_side: str | Sequence[str] = "left",
        **kwargs: object,
    ) -> tuple[list[list[int]], AlignedBatchResult, list[DecodeStepResult]]:
        return generate_batch(
            self.model,
            prompts,
            max_new_tokens=max_new_tokens,
            padding_side=padding_side,
            **kwargs,  # type: ignore[arg-type]
        )
