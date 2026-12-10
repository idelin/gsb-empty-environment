"""Single-copy DiT AdaLN-Zero reference implementation."""

from __future__ import annotations

import torch
from torch import nn


class SingleCopyAdaLNZero(nn.Module):
    """Canonical full-width AdaLN-Zero modulation and residual application."""

    def __init__(
        self,
        hidden_size: int,
        cond_dim: int | None = None,
        eps: float = 1e-6,
        dtype: torch.dtype | None = None,
        device: torch.device | str | None = None,
        zero_init: bool = True,
        use_silu_condition: bool = True,
    ) -> None:
        super().__init__()
        self.hidden_size = hidden_size
        self.cond_dim = cond_dim if cond_dim is not None else hidden_size
        self.eps = eps
        self.condition_activation = nn.SiLU() if use_silu_condition else nn.Identity()

        self.norm1 = nn.LayerNorm(
            hidden_size,
            eps=eps,
            elementwise_affine=False,
            dtype=dtype,
            device=device,
        )
        self.norm2 = nn.LayerNorm(
            hidden_size,
            eps=eps,
            elementwise_affine=False,
            dtype=dtype,
            device=device,
        )
        self.modulation_proj = nn.Linear(
            self.cond_dim,
            6 * hidden_size,
            dtype=dtype,
            device=device,
        )
        if zero_init:
            nn.init.zeros_(self.modulation_proj.weight)
            nn.init.zeros_(self.modulation_proj.bias)

    def modulation_parameters(self, cond: torch.Tensor) -> torch.Tensor:
        """Return the six modulation vectors as ``(B, 6, D)``."""
        condition = self.condition_activation(cond)
        projected = self.modulation_proj(condition)
        return projected.reshape(cond.shape[0], 6, self.hidden_size)

    @staticmethod
    def _apply_residual(
        hidden: torch.Tensor,
        normalized: torch.Tensor,
        shift: torch.Tensor,
        scale: torch.Tensor,
        gate: torch.Tensor,
        branch_fn,
    ) -> torch.Tensor:
        shift = shift.unsqueeze(1)
        scale = scale.unsqueeze(1)
        gate = gate.unsqueeze(1)
        modulated = normalized * (1.0 + scale) + shift
        branch = torch.tanh(modulated) if branch_fn is None else branch_fn(modulated)
        return hidden + gate * branch

    def forward_with_modulation(
        self,
        hidden: torch.Tensor,
        cond: torch.Tensor,
        branch_fn=None,
    ) -> tuple[torch.Tensor, torch.Tensor]:
        modulation = self.modulation_parameters(cond)
        normalized1 = self.norm1(hidden)
        output = self._apply_residual(
            hidden,
            normalized1,
            modulation[:, 0],
            modulation[:, 1],
            modulation[:, 2],
            branch_fn,
        )

        normalized2 = self.norm2(output)
        output = self._apply_residual(
            output,
            normalized2,
            modulation[:, 3],
            modulation[:, 4],
            modulation[:, 5],
            branch_fn,
        )
        return output, modulation

    def forward(self, hidden: torch.Tensor, cond: torch.Tensor, branch_fn=None) -> torch.Tensor:
        output, _ = self.forward_with_modulation(hidden, cond, branch_fn=branch_fn)
        return output
