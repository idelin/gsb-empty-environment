"""Deterministic quantization-grid rounding.

The important detail is the explicit tie window.  Two mathematically equal
values can differ by a few ULPs when they are produced by different shards or
different reduction orders.  If such a value lies on a half-grid point, a
naive ``round`` can send the two copies to opposite integers.  We classify the
value as a tie whenever its fractional part is within ``tie_eps`` of ``0.5``
and apply a single, branch-free tie rule.
"""

from __future__ import annotations

import torch


_VALID_ROUNDING = {
    "half_even",
    "half_even_even",
    "bankers",
    "half_away",
    "half_away_from_zero",
    "round",
}


def _canonical_rounding(rounding: str) -> str:
    name = str(rounding).lower().replace("-", "_")
    if name not in _VALID_ROUNDING:
        raise ValueError(
            f"unsupported rounding mode {rounding!r}; expected one of "
            f"{sorted(_VALID_ROUNDING)}"
        )
    if name in {"half_even_even", "bankers", "round"}:
        return "half_even"
    if name in {"half_away_from_zero"}:
        return "half_away"
    return name


def stable_round(
    values: torch.Tensor,
    *,
    tie_eps: float = 1e-6,
    rounding: str = "half_even",
) -> torch.Tensor:
    """Round ``values`` to integers with a deterministic half-grid rule.

    Parameters
    ----------
    values:
        Floating point grid coordinates, normally ``x / scale + zero_point``.
    tie_eps:
        Fractional tolerance used to treat a value as a half-grid tie.  The
        default is intentionally a little larger than float32 round-off for the
        small integer coordinates used by 8-bit quantization.
    rounding:
        ``"half_even"`` (default, PyTorch-compatible banker's rounding) or
        ``"half_away"`` (round half away from zero).
    """

    mode = _canonical_rounding(rounding)
    if tie_eps < 0:
        raise ValueError("tie_eps must be non-negative")

    values = values.to(torch.float64) if values.dtype == torch.float64 else values.to(torch.float32)

    if tie_eps == 0:
        if mode == "half_away":
            return torch.sign(values) * torch.floor(torch.abs(values) + 0.5)
        return torch.round(values)

    lower = torch.floor(values)
    fraction = values - lower

    # ``fraction`` can be slightly outside [0, 1) for very large coordinates.
    # Clamping keeps the tie classification stable in that case.
    fraction = torch.clamp(fraction, 0.0, 1.0)
    is_tie = torch.abs(fraction - 0.5) <= float(tie_eps)

    if mode == "half_even":
        parity = torch.remainder(lower, 2.0)
        even_value = torch.where(parity == 0, lower, lower + 1.0)
        normal_value = torch.round(values)
        return torch.where(is_tie, even_value, normal_value)

    sign = torch.where(values < 0, -torch.ones_like(values), torch.ones_like(values))
    magnitude = torch.abs(values)
    away_value = sign * (torch.floor(magnitude) + 1.0)
    normal_value = sign * torch.floor(magnitude + 0.5)
    return torch.where(is_tie, away_value, normal_value)
