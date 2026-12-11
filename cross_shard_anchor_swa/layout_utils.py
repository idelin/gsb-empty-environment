"""Tensor-layout normalization to the internal ``(B, H, S, D)`` convention."""

from __future__ import annotations

from typing import Callable, Tuple

import torch

RestoreFn = Callable[[torch.Tensor], torch.Tensor]


def normalize_bhsd(
    query: torch.Tensor,
    key: torch.Tensor,
    value: torch.Tensor,
    layout: str = "BHSD",
) -> Tuple[torch.Tensor, torch.Tensor, torch.Tensor, RestoreFn]:
    """Normalize Q/K/V to ``(B, H, S, D)`` and return an output restore fn.

    Supported layouts:

    * ``"BHSD"`` (default, 4D): ``(batch, heads, seq, head_dim)``.
    * ``"BSHD"`` (4D): ``(batch, seq, heads, head_dim)``.
    * ``"SHD"`` (3D): ``(seq, heads, head_dim)``, batch size 1.
    * ``"BSD"`` (3D): ``(batch, seq, head_dim)`` with one head.
    * 2D ``(seq, head_dim)``: treated as batch=1, heads=1 and restored to 2D.
    """
    layout = layout.upper()

    if query.ndim == 2:
        if not (key.ndim == 2 and value.ndim == 2):
            raise ValueError("2D Q/K/V must all be 2D (S, D)")
        q = query.unsqueeze(0).unsqueeze(0)
        k = key.unsqueeze(0).unsqueeze(0)
        v = value.unsqueeze(0).unsqueeze(0)

        def restore(output: torch.Tensor) -> torch.Tensor:
            return output[0, 0]

        return q, k, v, restore

    if query.ndim == 3:
        if layout == "SHD":
            q = query.unsqueeze(0).transpose(1, 2)
            k = key.unsqueeze(0).transpose(1, 2)
            v = value.unsqueeze(0).transpose(1, 2)

            def restore(output: torch.Tensor) -> torch.Tensor:
                return output.transpose(1, 2).squeeze(0)

            return q, k, v, restore
        if layout == "BSD":
            q = query.unsqueeze(1)
            k = key.unsqueeze(1)
            v = value.unsqueeze(1)

            def restore(output: torch.Tensor) -> torch.Tensor:
                return output.squeeze(1)

            return q, k, v, restore
        raise ValueError(f"unsupported 3D layout {layout!r}; use 'SHD' or 'BSD'")

    if query.ndim == 4:
        if layout == "BHSD":
            return query, key, value, lambda output: output
        if layout == "BSHD":
            q = query.transpose(1, 2)
            k = key.transpose(1, 2)
            v = value.transpose(1, 2)

            def restore(output: torch.Tensor) -> torch.Tensor:
                return output.transpose(1, 2)

            return q, k, v, restore
        raise ValueError(f"unsupported 4D layout {layout!r}; use 'BHSD' or 'BSHD'")

    raise ValueError(f"unsupported tensor rank {query.ndim}; expected 2, 3 or 4")


def normalize_valid_mask(
    valid_mask: torch.Tensor | None,
    batch: int,
    seq_len: int,
    device: torch.device,
) -> torch.Tensor | None:
    """Normalize an optional ``(S,)`` or ``(B, S)`` bool mask to ``(B, S)``."""
    if valid_mask is None:
        return None
    mask = valid_mask.to(device=device, dtype=torch.bool)
    if mask.ndim == 1:
        if mask.shape[0] != seq_len:
            raise ValueError("valid_mask length must equal sequence length")
        mask = mask.unsqueeze(0).expand(batch, seq_len).contiguous()
    elif mask.ndim == 2:
        if mask.shape != (batch, seq_len):
            raise ValueError(
                f"valid_mask shape {tuple(mask.shape)} does not match ({batch}, {seq_len})"
            )
    else:
        raise ValueError("valid_mask must be 1D (S,) or 2D (B, S)")
    return mask
