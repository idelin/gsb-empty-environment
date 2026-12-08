"""Result and parameter containers used by the grouped fake-quant pipeline."""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Iterator, Optional, Tuple

import torch


@dataclass
class GroupedQParams:
    """Quantization parameters for contiguous groups of a tensor.

    ``scale`` and ``zero_point`` have one entry per group.  For a tensor whose
    quantized dimension has length ``L`` and ``group_size = g`` the parameter
    shape is ``x.shape[:dim] + (ceil(L / g),) + x.shape[dim + 1:]`` when the
    observer keeps leading dimensions, or just ``(ceil(L / g),)`` when channel
    statistics are reduced across leading dimensions.

    The object is deliberately iterable so that the common
    ``scale, zero_point = calibrate(...)`` form also works.
    """

    scale: torch.Tensor
    zero_point: torch.Tensor
    quant_min: int
    quant_max: int
    group_size: int
    dim: int = -1
    symmetric: bool = True
    num_groups: int = 0
    version: int = 0

    def __post_init__(self) -> None:
        if not torch.is_tensor(self.scale) or not torch.is_tensor(self.zero_point):
            raise TypeError("scale and zero_point must be torch.Tensor instances")
        if self.scale.shape != self.zero_point.shape:
            raise ValueError(
                f"scale shape {tuple(self.scale.shape)} does not match "
                f"zero_point shape {tuple(self.zero_point.shape)}"
            )
        if self.scale.numel() == 0:
            raise ValueError("scale/zero_point must contain at least one group")
        if not self.num_groups:
            self.num_groups = 1 if self.scale.ndim == 0 else int(self.scale.shape[-1])

    def __iter__(self) -> Iterator[torch.Tensor]:
        yield self.scale
        yield self.zero_point

    def __len__(self) -> int:
        return 2

    def __getitem__(self, index: int) -> torch.Tensor:
        if index == 0:
            return self.scale
        if index == 1:
            return self.zero_point
        raise IndexError(index)

    @property
    def shape(self) -> Tuple[int, ...]:
        return tuple(self.scale.shape)

    @property
    def zp(self) -> torch.Tensor:
        return self.zero_point

    @property
    def qmin(self) -> int:
        return self.quant_min

    @property
    def qmax(self) -> int:
        return self.quant_max

    @property
    def num_bits(self) -> int:
        span = int(self.quant_max) - int(self.quant_min)
        return int(span.bit_length())

    def clone(self) -> "GroupedQParams":
        return GroupedQParams(
            scale=self.scale.clone(),
            zero_point=self.zero_point.clone(),
            quant_min=self.quant_min,
            quant_max=self.quant_max,
            group_size=self.group_size,
            dim=self.dim,
            symmetric=self.symmetric,
            num_groups=self.num_groups,
            version=self.version,
        )

    def detach(self) -> "GroupedQParams":
        return GroupedQParams(
            scale=self.scale.detach(),
            zero_point=self.zero_point.detach(),
            quant_min=self.quant_min,
            quant_max=self.quant_max,
            group_size=self.group_size,
            dim=self.dim,
            symmetric=self.symmetric,
            num_groups=self.num_groups,
            version=self.version,
        )

    def to(
        self,
        device: Optional[torch.device] = None,
        dtype: Optional[torch.dtype] = None,
    ) -> "GroupedQParams":
        return GroupedQParams(
            scale=self.scale.to(device=device, dtype=dtype),
            zero_point=self.zero_point.to(device=device),
            quant_min=self.quant_min,
            quant_max=self.quant_max,
            group_size=self.group_size,
            dim=self.dim,
            symmetric=self.symmetric,
            num_groups=self.num_groups,
            version=self.version,
        )

    def is_same(self, other: "GroupedQParams") -> bool:
        return (
            torch.equal(self.scale, other.scale)
            and torch.equal(self.zero_point, other.zero_point)
            and self.quant_min == other.quant_min
            and self.quant_max == other.quant_max
            and self.group_size == other.group_size
            and self.symmetric == other.symmetric
        )


@dataclass
class FrozenGroupedQParams:
    """Immutable view of :class:`GroupedQParams` for repeated calibration."""

    params: GroupedQParams

    def __iter__(self) -> Iterator[torch.Tensor]:
        yield from self.params

    @property
    def scale(self) -> torch.Tensor:
        return self.params.scale

    @property
    def zero_point(self) -> torch.Tensor:
        return self.params.zero_point


@dataclass
class FakeQuantResult:
    """Detailed output of a grouped fake-quantization pass."""

    fake_quantized: torch.Tensor
    scale: torch.Tensor
    zero_point: torch.Tensor
    quant_min: int
    quant_max: int
    group_size: int
    dim: int
    symmetric: bool
    grid: torch.Tensor
    clamped_grid: torch.Tensor
    lower_clamped: torch.Tensor
    upper_clamped: torch.Tensor
    valid_mask: torch.Tensor
    qparams: Optional[GroupedQParams] = None
    extras: dict = field(default_factory=dict)

    @property
    def quantized(self) -> torch.Tensor:
        return self.fake_quantized

    @property
    def output(self) -> torch.Tensor:
        return self.fake_quantized

    @property
    def fake(self) -> torch.Tensor:
        return self.fake_quantized

    @property
    def boundary_mask(self) -> torch.Tensor:
        return self.lower_clamped | self.upper_clamped

    @property
    def clamped_mask(self) -> torch.Tensor:
        return self.boundary_mask

    @property
    def clamp_mask(self) -> torch.Tensor:
        return self.boundary_mask

    @property
    def overflow_mask(self) -> torch.Tensor:
        return self.upper_clamped

    @property
    def underflow_mask(self) -> torch.Tensor:
        return self.lower_clamped

    @property
    def lower_mask(self) -> torch.Tensor:
        return self.lower_clamped

    @property
    def upper_mask(self) -> torch.Tensor:
        return self.upper_clamped

    @property
    def quantized_grid(self) -> torch.Tensor:
        return self.grid

    @property
    def mask(self) -> torch.Tensor:
        return self.boundary_mask

    @property
    def padding_mask(self) -> torch.Tensor:
        return ~self.valid_mask

    def as_tuple(self) -> Tuple[torch.Tensor, torch.Tensor, torch.Tensor]:
        return self.fake_quantized, self.scale, self.zero_point


# A descriptive alias used by some callers.
GroupedQuantResult = FakeQuantResult
