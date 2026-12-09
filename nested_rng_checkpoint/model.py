"""Deterministic residual network used to exercise nested replay."""

from __future__ import annotations

from collections.abc import Sequence

import torch
from torch import nn

from .checkpoint import NestedCheckpointRunner
from .rng import (
    RNGCoordinationError,
    RNGCoordinator,
    coordinated_dropout,
    coordinated_stochastic_depth,
)


class CoordinatedDropout(nn.Module):
    def __init__(self, probability: float = 0.1) -> None:
        super().__init__()
        if not 0.0 <= float(probability) < 1.0:
            raise ValueError("dropout probability must be in [0, 1)")
        self.probability = float(probability)

    def forward(
        self,
        x: torch.Tensor,
        sample_ids: Sequence[int] | torch.Tensor,
        coordinator: RNGCoordinator,
        scope: str,
        branch: str | int | None = None,
    ) -> torch.Tensor:
        return coordinated_dropout(
            x,
            self.probability,
            coordinator,
            scope,
            sample_ids,
            branch=branch,
            training=self.training,
        )


class StochasticDepth(nn.Module):
    def __init__(self, drop_probability: float = 0.1) -> None:
        super().__init__()
        if not 0.0 <= float(drop_probability) <= 1.0:
            raise ValueError("stochastic depth probability must be in [0, 1]")
        self.drop_probability = float(drop_probability)

    def forward(
        self,
        residual: torch.Tensor,
        sample_ids: Sequence[int] | torch.Tensor,
        coordinator: RNGCoordinator,
        scope: str,
        branch: str | int | None = None,
        active: torch.Tensor | Sequence[bool] | None = None,
    ) -> torch.Tensor:
        return coordinated_stochastic_depth(
            residual,
            self.drop_probability,
            coordinator,
            scope,
            sample_ids,
            branch=branch,
            active=active,
            training=self.training,
        )


class ResidualBranch(nn.Module):
    def __init__(
        self,
        d_model: int,
        hidden_dim: int,
        dropout_probability: float,
        stochastic_depth_probability: float,
        branch_id: str,
    ) -> None:
        super().__init__()
        self.branch_id = str(branch_id)
        self.norm = nn.LayerNorm(d_model)
        self.fc1 = nn.Linear(d_model, hidden_dim)
        self.activation = nn.GELU()
        self.dropout1 = CoordinatedDropout(dropout_probability)
        self.fc2 = nn.Linear(hidden_dim, d_model)
        self.dropout2 = CoordinatedDropout(dropout_probability)
        self.drop_path = StochasticDepth(stochastic_depth_probability)

    def forward(
        self,
        x: torch.Tensor,
        sample_ids: Sequence[int] | torch.Tensor,
        coordinator: RNGCoordinator,
        scope: str,
        active: torch.Tensor | Sequence[bool] | None = None,
    ) -> torch.Tensor:
        hidden = self.norm(x)
        hidden = self.fc1(hidden)
        hidden = self.activation(hidden)
        hidden = self.dropout1(
            hidden, sample_ids, coordinator, f"{scope}.dropout1", branch=self.branch_id
        )
        hidden = self.fc2(hidden)
        hidden = self.dropout2(
            hidden, sample_ids, coordinator, f"{scope}.dropout2", branch=self.branch_id
        )
        hidden = self.drop_path(
            hidden,
            sample_ids,
            coordinator,
            f"{scope}.stochastic_depth",
            branch=self.branch_id,
            active=active,
        )
        return hidden


class ResidualBlock(nn.Module):
    def __init__(
        self,
        block_index: int,
        d_model: int,
        hidden_dim: int,
        dropout_probability: float,
        stochastic_depth_probability: float,
        num_branches: int = 1,
        conditional_skip: bool = False,
        skip_modulus: int = 3,
        force_skip: bool = False,
    ) -> None:
        super().__init__()
        if num_branches < 1:
            raise ValueError("num_branches must be at least 1")
        if skip_modulus < 2:
            raise ValueError("skip_modulus must be at least 2")
        self.block_index = int(block_index)
        self.conditional_skip = bool(conditional_skip)
        self.skip_modulus = int(skip_modulus)
        self.force_skip = bool(force_skip)
        self.branches = nn.ModuleList(
            [
                ResidualBranch(
                    d_model=d_model,
                    hidden_dim=hidden_dim,
                    dropout_probability=dropout_probability,
                    stochastic_depth_probability=stochastic_depth_probability,
                    branch_id=f"branch-{branch_index}",
                )
                for branch_index in range(num_branches)
            ]
        )

    def _active_mask(
        self, sample_ids: Sequence[int] | torch.Tensor, batch_size: int, device: torch.device
    ) -> torch.Tensor:
        if isinstance(sample_ids, torch.Tensor):
            ids = sample_ids.detach().to(device=device, dtype=torch.long).reshape(-1)
        else:
            ids = torch.tensor(list(sample_ids), dtype=torch.long, device=device)
        if ids.shape != (batch_size,):
            raise ValueError(f"sample ids shape {tuple(ids.shape)} != batch size {batch_size}")
        return (ids % self.skip_modulus != 0)

    def forward(
        self,
        x: torch.Tensor,
        sample_ids: Sequence[int] | torch.Tensor | None = None,
        coordinator: RNGCoordinator | None = None,
    ) -> torch.Tensor:
        if self.force_skip:
            return x
        if coordinator is None:
            raise RNGCoordinationError("ResidualBlock requires an RNGCoordinator")
        if sample_ids is None:
            sample_ids = torch.arange(x.shape[0], dtype=torch.long, device=x.device)

        active = None
        if self.conditional_skip:
            active = self._active_mask(sample_ids, x.shape[0], x.device)

        scope = f"block.{self.block_index}"
        branch_outputs = [
            branch(x, sample_ids, coordinator, scope, active=active) for branch in self.branches
        ]
        combined = torch.stack(branch_outputs, dim=0).mean(dim=0)
        return x + combined


class NestedResidualNetwork(nn.Module):
    """Sequence residual network with coordinated dropout and stochastic depth."""

    def __init__(
        self,
        input_dim: int = 16,
        d_model: int = 16,
        hidden_dim: int = 32,
        num_layers: int = 8,
        num_classes: int = 5,
        dropout_rates: Sequence[float] = (0.1,),
        stochastic_depth_rates: Sequence[float] = (0.05,),
        num_branches: int = 1,
        checkpoint_depth: int = 1,
        rng_seed: int = 0,
        conditional_skip_layers: Sequence[int] = (),
        force_skip_layers: Sequence[int] = (),
        skip_modulus: int = 3,
    ) -> None:
        super().__init__()
        if num_layers < 1:
            raise ValueError("num_layers must be at least 1")
        if not dropout_rates or not stochastic_depth_rates:
            raise ValueError("random-rate sequences must not be empty")

        self.rng = RNGCoordinator(seed=int(rng_seed))
        self.input_dim = int(input_dim)
        self.d_model = int(d_model)
        self.num_classes = int(num_classes)
        self.input_projection = nn.Linear(input_dim, d_model)
        self.input_norm = nn.LayerNorm(d_model)

        conditional = set(int(index) for index in conditional_skip_layers)
        forced = set(int(index) for index in force_skip_layers)
        blocks = []
        for layer_index in range(num_layers):
            dropout_rate = float(dropout_rates[layer_index % len(dropout_rates)])
            stochastic_rate = float(
                stochastic_depth_rates[layer_index % len(stochastic_depth_rates)]
            )
            blocks.append(
                ResidualBlock(
                    block_index=layer_index,
                    d_model=d_model,
                    hidden_dim=hidden_dim,
                    dropout_probability=dropout_rate,
                    stochastic_depth_probability=stochastic_rate,
                    num_branches=num_branches,
                    conditional_skip=layer_index in conditional,
                    skip_modulus=skip_modulus,
                    force_skip=layer_index in forced,
                )
            )

        self.blocks = NestedCheckpointRunner(blocks, depth=checkpoint_depth)
        self.output_norm = nn.LayerNorm(d_model)
        self.classifier = nn.Linear(d_model, num_classes)
        self._initialize_parameters()

    def _initialize_parameters(self) -> None:
        for module in self.modules():
            if isinstance(module, nn.Linear):
                nn.init.kaiming_normal_(module.weight, mode="fan_in", nonlinearity="relu")
                if module.bias is not None:
                    nn.init.zeros_(module.bias)

    def forward(
        self,
        x: torch.Tensor,
        sample_ids: Sequence[int] | torch.Tensor | None = None,
        coordinator: RNGCoordinator | None = None,
    ) -> torch.Tensor:
        if x.ndim == 2:
            x = x.unsqueeze(dim=1)
        if x.ndim != 3:
            raise ValueError(f"expected input shape (B, S, D), got {tuple(x.shape)}")
        if sample_ids is None:
            sample_ids = torch.arange(x.shape[0], dtype=torch.long, device=x.device)
        if isinstance(sample_ids, torch.Tensor) and sample_ids.shape[0] != x.shape[0]:
            raise ValueError("sample_ids length must match batch dimension")

        coordinator = coordinator if coordinator is not None else self.rng
        hidden = self.input_projection(x)
        hidden = self.input_norm(hidden)
        hidden = self.blocks(hidden, sample_ids, coordinator)
        hidden = self.output_norm(hidden)
        hidden = hidden.mean(dim=1)
        return self.classifier(hidden)
