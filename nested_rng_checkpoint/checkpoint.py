"""Embeddable nested activation checkpointing tree.

The runner builds a deterministic binary hierarchy. Depth zero executes the
ordinary reference graph. Depth one checkpoints every block. Greater depths add
outer checkpoint intervals around groups of already checkpointed blocks. All
stochastic masks are addressed by global sample ids, so replay is safe even
when an outer interval replays an inner checkpoint boundary.
"""

from __future__ import annotations

import inspect
from dataclasses import dataclass
from typing import Any, Callable, Sequence

import torch
from torch import nn


@dataclass(frozen=True)
class CheckpointProfile:
    enabled: bool = True
    depth: int = 1
    use_reentrant: bool = False
    preserve_rng_state: bool = True

    def __post_init__(self) -> None:
        if self.depth < 0:
            raise ValueError("checkpoint depth must be non-negative")


def _supported_checkpoint_kwargs(options: dict[str, Any]) -> dict[str, Any]:
    signature = inspect.signature(torch.utils.checkpoint.checkpoint)
    supported: set[str] = set()
    has_var_keyword = False
    for parameter in signature.parameters.values():
        if parameter.kind == inspect.Parameter.KEYWORD_ONLY:
            supported.add(parameter.name)
        elif parameter.kind == inspect.Parameter.VAR_KEYWORD:
            has_var_keyword = True
    if has_var_keyword:
        return dict(options)
    return {key: value for key, value in options.items() if key in supported}


def checkpoint_call(
    function: Callable[..., Any],
    *args: Any,
    profile: CheckpointProfile | None = None,
    scope: str = "checkpoint",
    **options: Any,
) -> Any:
    """Call ``function`` through PyTorch checkpoint when profiling is enabled."""

    if profile is None or not profile.enabled or profile.depth <= 0:
        return function(*args)

    checkpoint_options = {
        "use_reentrant": profile.use_reentrant,
        "preserve_rng_state": profile.preserve_rng_state,
        **options,
    }
    checkpoint_options = _supported_checkpoint_kwargs(checkpoint_options)
    try:
        return torch.utils.checkpoint.checkpoint(function, *args, **checkpoint_options)
    except RuntimeError as error:
        if "use_reentrant" in checkpoint_options:
            fallback = {
                key: value for key, value in checkpoint_options.items() if key != "use_reentrant"
            }
            return torch.utils.checkpoint.checkpoint(function, *args, **fallback)
        raise RuntimeError(f"checkpoint scope {scope!r} failed: {error}") from error


class NestedCheckpointRunner(nn.Module):
    """Run an ordered sequence with a configurable nested checkpoint tree."""

    def __init__(
        self,
        modules: Sequence[nn.Module],
        depth: int = 1,
        profile: CheckpointProfile | None = None,
    ) -> None:
        super().__init__()
        self.blocks = nn.ModuleList(list(modules))
        if profile is None:
            profile = CheckpointProfile(depth=depth)
        self.profile = profile
        self.depth = int(profile.depth)

    def _run_leaf_blocks(
        self,
        start: int,
        end: int,
        hidden: torch.Tensor,
        args: tuple[Any, ...],
        kwargs: dict[str, Any],
    ) -> torch.Tensor:
        for index in range(start, end):
            block = self.blocks[index]
            if self.profile.enabled and self.depth >= 1:
                hidden = checkpoint_call(
                    block,
                    hidden,
                    *args,
                    profile=self.profile,
                    scope=f"leaf-block-{index}",
                    **kwargs,
                )
            else:
                hidden = block(hidden, *args, **kwargs)
        return hidden

    def _run_interval(
        self,
        start: int,
        end: int,
        level: int,
        hidden: torch.Tensor,
        args: tuple[Any, ...],
        kwargs: dict[str, Any],
    ) -> torch.Tensor:
        if end <= start:
            return hidden
        if level <= 1 or end - start == 1:
            return self._run_leaf_blocks(start, end, hidden, args, kwargs)

        middle = (start + end) // 2

        def segment(value: torch.Tensor) -> torch.Tensor:
            value = self._run_interval(start, middle, level - 1, value, args, kwargs)
            value = self._run_interval(middle, end, level - 1, value, args, kwargs)
            return value

        return checkpoint_call(
            segment,
            hidden,
            profile=self.profile,
            scope=f"nested-L{level}-interval-{start}-{end}",
        )

    def forward(self, hidden: torch.Tensor, *args: Any, **kwargs: Any) -> torch.Tensor:
        return self._run_interval(0, len(self.blocks), self.depth, hidden, args, kwargs)


NestedCheckpointing = NestedCheckpointRunner
