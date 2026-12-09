"""Measurement of tensors retained by autograd for backward."""

from __future__ import annotations

from contextlib import contextmanager
from typing import Iterator

import torch


class SavedActivationMeter:
    """Account concurrently saved non-parameter tensor storage.

    ``saved_tensors_hooks`` sees exactly the tensors autograd packs for backward.
    The peak concurrent byte count is a direct activation-memory metric and is
    independent of process RSS, model weights and allocator fragmentation.
    """

    def __init__(self) -> None:
        self.current_bytes = 0
        self.peak_bytes = 0
        self.pack_count = 0
        self.excluded_parameter_bytes = 0

    def _pack(self, tensor: torch.Tensor) -> tuple[torch.Tensor, int] | torch.Tensor:
        if not isinstance(tensor, torch.Tensor):
            return tensor
        if isinstance(tensor, torch.nn.Parameter):
            self.excluded_parameter_bytes += tensor.numel() * tensor.element_size()
            return tensor
        size = tensor.numel() * tensor.element_size()
        self.current_bytes += size
        self.peak_bytes = max(self.peak_bytes, self.current_bytes)
        self.pack_count += 1
        return tensor, size

    def _unpack(self, packed: tuple[torch.Tensor, int] | torch.Tensor) -> torch.Tensor:
        if isinstance(packed, tuple) and len(packed) == 2:
            tensor, size = packed
            self.current_bytes = max(0, self.current_bytes - size)
            return tensor
        return packed

    @contextmanager
    def measure(self) -> Iterator["SavedActivationMeter"]:
        with torch.autograd.graph.saved_tensors_hooks(self._pack, self._unpack):
            yield self
