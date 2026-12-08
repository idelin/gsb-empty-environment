"""Weight versioning guards.

In interleaved scheduling a model chunk's forward and its matching backward
can be separated by many other operations.  If an optimizer step (or any
in-place weight mutation / parameter reload) runs in that window, the backward
would differentiate against the wrong parameter values and produce distorted
or missing gradients for the last microbatches.

:class:`WeightVersionRegistry` makes that hazard explicit.  Every parameter is
tagged with an integer version that is bumped only when the controller chooses
to commit new weights.  A forward records the installed version; the backward
re-checks it and raises :class:`WeightVersionError` on any mismatch.  All
versions are bumped together only after the full iteration's backwards have
completed, which is the only legal commit point for gradient accumulation.
"""

from __future__ import annotations

from typing import Dict, Iterable, List

import torch
import torch.nn as nn


class WeightVersionError(RuntimeError):
    """Raised when a backward sees a different weight version than its forward."""


class WeightVersionRegistry:
    """Tracks an immutable-at-use version token for every tracked parameter."""

    def __init__(self) -> None:
        self._version: Dict[nn.Parameter, int] = {}
        self._name: Dict[nn.Parameter, str] = {}
        self._global_version = 0

    def register_module(self, module: nn.Module, prefix: str = "") -> None:
        """Register every parameter of ``module`` under dotted names."""
        for name, param in module.named_parameters(prefix=prefix, recurse=True):
            if param not in self._version:
                self._version[param] = 0
                self._name[param] = name

    def register_parameters(self, params: Iterable[nn.Parameter]) -> None:
        for index, param in enumerate(params):
            if param not in self._version:
                self._version[param] = 0
                self._name[param] = f"param.{index}"

    def snapshot(self, params: Iterable[nn.Parameter]) -> Dict[nn.Parameter, int]:
        """Capture the currently installed version of each parameter."""
        return {p: self._version[p] for p in params}

    def assert_matches(self, snapshot: Dict[nn.Parameter, int]) -> None:
        """Assert every parameter still carries the version from ``snapshot``."""
        for param, seen_version in snapshot.items():
            current = self._version.get(param)
            if current != seen_version:
                raise WeightVersionError(
                    f"weight '{self._name.get(param, '?')}' changed from version "
                    f"{seen_version} to {current} between forward and backward; "
                    "an optimizer step or in-place overwrite fired too early"
                )

    def bump_all(self) -> int:
        """Advance every tracked parameter to a new version.

        This is the single legal way to mark a weight commit.  The engine only
        calls it after every microbatch backward for the iteration is done.
        Returns the new global version number.
        """
        self._global_version += 1
        for param in self._version:
            self._version[param] = self._global_version
        return self._global_version

    @property
    def global_version(self) -> int:
        return self._global_version

    def version_of(self, param: nn.Parameter) -> int:
        return self._version[param]

    def tracked_parameters(self) -> List[nn.Parameter]:
        return list(self._version.keys())

    @staticmethod
    def clone_weights(module: nn.Module) -> Dict[nn.Parameter, torch.Tensor]:
        """Deep-copy current parameter data (used by tests/optimizers)."""
        return {p: p.detach().clone() for p in module.parameters()}
