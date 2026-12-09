"""Rotary position embeddings used by the paged attention implementation."""

from __future__ import annotations

import math
from typing import Optional, Tuple

import torch


class RotaryEmbedding:
    """Precomputed rotary embedding frequencies.

    The default layout follows the Llama convention (the first and second
    halves of a head are rotated together).  ``interleaved=True`` implements
    the GPT-NeoX pair layout instead.
    """

    def __init__(
        self,
        dim: int,
        base: float = 10_000.0,
        *,
        interleaved: bool = False,
        device: Optional[torch.device] = None,
        dtype: torch.dtype = torch.float32,
    ) -> None:
        if dim <= 0 or dim % 2 != 0:
            raise ValueError("rotary dimension must be a positive even number")
        self.dim = int(dim)
        self.base = float(base)
        self.interleaved = bool(interleaved)
        self.device = torch.device(device) if device is not None else None
        self.dtype = dtype
        half = self.dim // 2
        inv_freq = 1.0 / (
            float(base)
            ** (torch.arange(0, half, dtype=torch.float32, device=self.device) / half)
        )
        self.inv_freq = inv_freq
        self._cache: dict[tuple[int, torch.device, torch.dtype], Tuple[torch.Tensor, torch.Tensor]] = {}

    def get_cos_sin(
        self,
        positions: torch.Tensor,
        *,
        device: Optional[torch.device] = None,
        dtype: Optional[torch.dtype] = None,
    ) -> Tuple[torch.Tensor, torch.Tensor]:
        """Return ``(cos, sin)`` with the final dimension equal to ``dim``."""

        if not torch.is_tensor(positions):
            positions = torch.as_tensor(positions, dtype=torch.float32)
        pos = positions.to(dtype=torch.float32)
        freq_dtype = torch.float32
        freqs = pos.unsqueeze(-1) * self.inv_freq.to(device=pos.device, dtype=freq_dtype)
        if self.interleaved:
            emb = freqs.repeat_interleave(2, dim=-1)
        else:
            emb = torch.cat((freqs, freqs), dim=-1)
        out_device = device if device is not None else emb.device
        out_dtype = dtype if dtype is not None else self.dtype
        return emb.cos().to(device=out_device, dtype=out_dtype), emb.sin().to(
            device=out_device, dtype=out_dtype
        )

    def rotate_half(self, x: torch.Tensor) -> torch.Tensor:
        if self.interleaved:
            first = x[..., 0::2]
            second = x[..., 1::2]
            return torch.stack((-second, first), dim=-1).flatten(-2)
        half = x.shape[-1] // 2
        first = x[..., :half]
        second = x[..., half:]
        return torch.cat((-second, first), dim=-1)

    def apply(
        self,
        x: torch.Tensor,
        cos: torch.Tensor,
        sin: torch.Tensor,
    ) -> torch.Tensor:
        """Apply RoPE to the final dimension of ``x``.

        ``cos``/``sin`` may be ``[..., seq, dim]`` or broadcastable against
        ``x``, which is normally ``[..., seq, heads, dim]`` or
        ``[..., seq, dim]``.
        """

        if x.shape[-1] != self.dim:
            raise ValueError(
                f"expected a {self.dim}-wide last dimension, got {x.shape[-1]}"
            )
        if (
            cos.dim() == x.dim() - 1
            and cos.shape[-1] == x.shape[-1]
            and cos.shape[-2] == x.shape[-3]
        ):
            cos = cos.unsqueeze(-2)
            sin = sin.unsqueeze(-2)
        cos = cos.to(device=x.device, dtype=x.dtype)
        sin = sin.to(device=x.device, dtype=x.dtype)
        return (x * cos) + (self.rotate_half(x) * sin)


def apply_rotary_pos_emb(
    x: torch.Tensor,
    cos: torch.Tensor,
    sin: torch.Tensor,
    *,
    interleaved: bool = False,
) -> torch.Tensor:
    """Apply RoPE without constructing a :class:`RotaryEmbedding`."""

    if x.shape[-1] % 2 != 0:
        raise ValueError("the last dimension of x must be even")
    if (
        cos.dim() == x.dim() - 1
        and cos.shape[-1] == x.shape[-1]
        and cos.shape[-2] == x.shape[-3]
    ):
        cos = cos.unsqueeze(-2)
        sin = sin.unsqueeze(-2)
    cos = cos.to(device=x.device, dtype=x.dtype)
    sin = sin.to(device=x.device, dtype=x.dtype)
    if interleaved:
        first = x[..., 0::2]
        second = x[..., 1::2]
        rotated = torch.stack((-second, first), dim=-1).flatten(-2)
    else:
        half = x.shape[-1] // 2
        first = x[..., :half]
        second = x[..., half:]
        rotated = torch.cat((-second, first), dim=-1)
    return (x * cos) + (rotated * sin)


def rotate_half(x: torch.Tensor) -> torch.Tensor:
    """Llama-style half rotation helper."""

    half = x.shape[-1] // 2
    return torch.cat((-x[..., half:], x[..., :half]), dim=-1)


def make_rope_tables(
    positions: torch.Tensor,
    dim: int,
    *,
    base: float = 10_000.0,
    interleaved: bool = False,
    dtype: torch.dtype = torch.float32,
) -> Tuple[torch.Tensor, torch.Tensor]:
    """Convenience function for generating RoPE tables."""

    rope = RotaryEmbedding(
        dim,
        base=base,
        interleaved=interleaved,
        device=positions.device if torch.is_tensor(positions) else None,
        dtype=dtype,
    )
    return rope.get_cos_sin(positions, dtype=dtype)

