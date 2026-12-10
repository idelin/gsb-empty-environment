"""CPU-simulated cross-shard AdaLN-Zero module with explicit gradient gathering."""

from __future__ import annotations

from typing import Callable

import torch
import torch.nn.functional as F
from torch import nn

from .reference import SingleCopyAdaLNZero
from .sharding import ShardPlan, make_shard_plan


def global_layer_norm_shards(
    hidden_shards: list[torch.Tensor],
    eps: float,
) -> tuple[list[torch.Tensor], torch.Tensor, torch.Tensor]:
    """Apply LayerNorm using cross-shard sum and centered-square reductions."""

    if not hidden_shards:
        raise ValueError("hidden_shards must not be empty")
    hidden_size = sum(shard.shape[-1] for shard in hidden_shards)
    if hidden_size == 0:
        raise ValueError("cannot normalize an empty feature dimension")

    local_sums = [shard.sum(dim=-1, keepdim=True) for shard in hidden_shards]
    total_sum = torch.stack(local_sums, dim=0).sum(dim=0)
    mean = total_sum / hidden_size

    centered_square_sums = [
        (shard - mean).square().sum(dim=-1, keepdim=True) for shard in hidden_shards
    ]
    variance = torch.stack(centered_square_sums, dim=0).sum(dim=0) / hidden_size
    inverse_std = torch.rsqrt(variance + eps)

    normalized = [(shard - mean) * inverse_std for shard in hidden_shards]
    return normalized, mean, variance


class ShardedAdaLNProjection(nn.Module):
    """One logical ``Linear(C, 6D)`` projection represented by feature shards."""

    def __init__(
        self,
        plan: ShardPlan,
        cond_dim: int,
        dtype: torch.dtype | None = None,
        device: torch.device | str | None = None,
    ) -> None:
        super().__init__()
        self.plan = plan
        self.cond_dim = cond_dim
        self.weight_shards = nn.ParameterList()
        self.bias_shards = nn.ParameterList()

        for shard_size in plan.sizes:
            self.weight_shards.append(
                nn.Parameter(
                    torch.empty(6 * shard_size, cond_dim, dtype=dtype, device=device)
                )
            )
            self.bias_shards.append(
                nn.Parameter(torch.empty(6 * shard_size, dtype=dtype, device=device))
            )

    def load_full_projection(self, weight: torch.Tensor, bias: torch.Tensor) -> None:
        """Copy a canonical ``(6D, C)`` projection into group-aware shard rows."""

        expected_weight = (6 * self.plan.total_size, self.cond_dim)
        if tuple(weight.shape) != expected_weight:
            raise ValueError(f"weight shape {tuple(weight.shape)} != {expected_weight}")
        if tuple(bias.shape) != (6 * self.plan.total_size,):
            raise ValueError(f"bias shape {tuple(bias.shape)} is invalid")

        weight_by_group = weight.detach().reshape(6, self.plan.total_size, self.cond_dim)
        bias_by_group = bias.detach().reshape(6, self.plan.total_size)

        with torch.no_grad():
            for index, (offset, shard_size) in enumerate(self.plan.bounds()):
                weight_slice = weight_by_group[
                    :, offset : offset + shard_size, :
                ].reshape(6 * shard_size, self.cond_dim)
                bias_slice = bias_by_group[:, offset : offset + shard_size].reshape(
                    6 * shard_size
                )
                self.weight_shards[index].copy_(weight_slice)
                self.bias_shards[index].copy_(bias_slice)

    def forward(self, cond: torch.Tensor) -> list[torch.Tensor]:
        modulation_shards: list[torch.Tensor] = []
        for weight, bias, shard_size in zip(
            self.weight_shards, self.bias_shards, self.plan.sizes
        ):
            projected = F.linear(cond, weight, bias)
            modulation_shards.append(
                projected.reshape(cond.shape[0], 6, shard_size)
            )
        return modulation_shards

    def gather_full_weight(self) -> torch.Tensor:
        shard_weights = [
            weight.reshape(6, shard_size, self.cond_dim)
            for weight, shard_size in zip(self.weight_shards, self.plan.sizes)
        ]
        return torch.cat(shard_weights, dim=1).reshape(6 * self.plan.total_size, self.cond_dim)

    def gather_full_bias(self) -> torch.Tensor:
        shard_biases = [
            bias.reshape(6, shard_size)
            for bias, shard_size in zip(self.bias_shards, self.plan.sizes)
        ]
        return torch.cat(shard_biases, dim=1).reshape(6 * self.plan.total_size)

    def gather_weight_gradient(self) -> torch.Tensor:
        """Concatenate disjoint row gradients in canonical group-major order."""

        gradient_shards: list[torch.Tensor] = []
        for weight, shard_size in zip(self.weight_shards, self.plan.sizes):
            if weight.grad is None:
                raise RuntimeError("weight gradient is unavailable; call backward first")
            gradient_shards.append(weight.grad.reshape(6, shard_size, self.cond_dim))
        return torch.cat(gradient_shards, dim=1).reshape(
            6 * self.plan.total_size, self.cond_dim
        )

    def gather_bias_gradient(self) -> torch.Tensor:
        gradient_shards: list[torch.Tensor] = []
        for bias, shard_size in zip(self.bias_shards, self.plan.sizes):
            if bias.grad is None:
                raise RuntimeError("bias gradient is unavailable; call backward first")
            gradient_shards.append(bias.grad.reshape(6, shard_size))
        return torch.cat(gradient_shards, dim=1).reshape(6 * self.plan.total_size)


class CrossShardAdaLNZero(nn.Module):
    """Run AdaLN-Zero with the hidden feature axis split across logical units."""

    def __init__(
        self,
        hidden_size: int,
        cond_dim: int | None = None,
        num_shards: int = 1,
        shard_sizes: tuple[int, ...] | list[int] | None = None,
        eps: float = 1e-6,
        dtype: torch.dtype | None = None,
        device: torch.device | str | None = None,
        remainder_location: str = "first",
        branch_fn: Callable[[torch.Tensor], torch.Tensor] | None = None,
        use_silu_condition: bool = True,
    ) -> None:
        super().__init__()
        self.hidden_size = hidden_size
        self.cond_dim = cond_dim if cond_dim is not None else hidden_size
        self.eps = eps
        self.branch_fn = branch_fn
        self.condition_activation = (
            nn.SiLU() if use_silu_condition else nn.Identity()
        )
        self.plan = make_shard_plan(
            hidden_size,
            num_shards,
            shard_sizes=shard_sizes,
            remainder_location=remainder_location,
        )
        self.projection = ShardedAdaLNProjection(
            self.plan,
            self.cond_dim,
            dtype=dtype,
            device=device,
        )

    def load_reference(self, reference: SingleCopyAdaLNZero) -> "CrossShardAdaLNZero":
        if reference.hidden_size != self.hidden_size:
            raise ValueError("reference hidden_size mismatch")
        if reference.cond_dim != self.cond_dim:
            raise ValueError("reference cond_dim mismatch")
        self.eps = reference.eps
        self.projection.load_full_projection(
            reference.modulation_proj.weight,
            reference.modulation_proj.bias,
        )
        return self

    def split_hidden(self, hidden: torch.Tensor) -> list[torch.Tensor]:
        return [
            hidden[..., offset : offset + shard_size]
            for offset, shard_size in self.plan.bounds()
        ]

    @staticmethod
    def gather_hidden(shards: list[torch.Tensor]) -> torch.Tensor:
        return torch.cat(shards, dim=-1)

    def gather_modulation(self, modulation_shards: list[torch.Tensor]) -> torch.Tensor:
        groups = [
            torch.cat([shard[:, group, :] for shard in modulation_shards], dim=-1)
            for group in range(6)
        ]
        return torch.stack(groups, dim=1)

    def _modulated_residual_shards(
        self,
        hidden_shards: list[torch.Tensor],
        modulation_shards: list[torch.Tensor],
        group_offset: int,
    ) -> list[torch.Tensor]:
        normalized_shards, _, _ = global_layer_norm_shards(hidden_shards, self.eps)
        updated_shards: list[torch.Tensor] = []

        for hidden_shard, normalized, modulation, shard_size in zip(
            hidden_shards, normalized_shards, modulation_shards, self.plan.sizes
        ):
            shift = modulation[:, group_offset, :].unsqueeze(1)
            scale = modulation[:, group_offset + 1, :].unsqueeze(1)
            gate = modulation[:, group_offset + 2, :].unsqueeze(1)
            modulated = normalized * (1.0 + scale) + shift
            branch = torch.tanh(modulated) if self.branch_fn is None else self.branch_fn(modulated)
            updated_shards.append(hidden_shard + gate * branch)

        return updated_shards

    def forward(
        self,
        hidden: torch.Tensor,
        cond: torch.Tensor,
        return_parts: bool = False,
    ) -> torch.Tensor | tuple[torch.Tensor, torch.Tensor, list[torch.Tensor], list[torch.Tensor]]:
        if hidden.shape[-1] != self.hidden_size:
            raise ValueError(
                f"hidden last dimension {hidden.shape[-1]} != {self.hidden_size}"
            )
        if cond.shape[1] != self.cond_dim:
            raise ValueError(f"cond dimension {cond.shape[1]} != {self.cond_dim}")

        hidden_shards = self.split_hidden(hidden)
        condition = self.condition_activation(cond)
        modulation_shards = self.projection(condition)

        hidden_shards = self._modulated_residual_shards(
            hidden_shards, modulation_shards, group_offset=0
        )
        hidden_shards = self._modulated_residual_shards(
            hidden_shards, modulation_shards, group_offset=3
        )

        output = self.gather_hidden(hidden_shards)
        modulation = self.gather_modulation(modulation_shards)
        if return_parts:
            return output, modulation, hidden_shards, modulation_shards
        return output
