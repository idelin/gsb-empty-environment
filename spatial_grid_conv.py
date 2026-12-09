"""Tiled, mask-aware 2-D convolution and GroupNorm for CPU PyTorch.

The public entry points are:

``tiled_conv2d``
    A tiled equivalent of ``torch.nn.functional.conv2d``.  The input may
    contain arbitrary values in padded locations; only values covered by the
    per-sample valid mask participate in the result or receive gradients.

``tiled_group_norm``
    GroupNorm whose statistics contain only valid spatial positions.  The
    statistics are accumulated over the supplied tiling, so no full-image
    temporary is created by the normalization itself.

``SpatialGridConv2d``, ``SpatialGridGroupNorm``, ``SpatialGridBlock`` and
``SpatialGridNetwork``
    Module forms suitable for a normal PyTorch training loop.

All operations are differentiable and use only CPU PyTorch plus the Python
standard library.
"""

from __future__ import annotations

from collections.abc import Sequence
from math import ceil, floor
from typing import Any

import torch
import torch.nn as nn
import torch.nn.functional as F

__all__ = [
    "GridConv2d",
    "GridGroupNorm",
    "GridConvGroupNormNetwork",
    "GridResidualBlock",
    "DistributedConv2d",
    "DistributedConvGroupNormNetwork",
    "DistributedGroupNorm",
    "SpatialGridBlock",
    "SpatialGridConv2d",
    "SpatialGridConvGroupNorm",
    "SpatialGridGroupNorm",
    "SpatialGridConvNorm2d",
    "SpatialGridNetwork",
    "SpatialGridResidualBlock",
    "TiledConv2d",
    "TiledConvGroupNorm",
    "TiledGroupNorm",
    "TiledResidualBlock",
    "TiledSpatialNetwork",
    "conv_output_size",
    "grid_conv2d",
    "grid_group_norm",
    "normalize_grid",
    "spatial_grid_conv2d",
    "spatial_grid_group_norm",
    "tiled_conv2d",
    "tiled_group_norm",
    "valid_extents",
]


_PAIR = tuple[int, int]
_PADS = tuple[int, int, int, int]
_RECT = tuple[int, int, int, int]


def _pair(value: int | Sequence[int], name: str) -> _PAIR:
    if isinstance(value, torch.Tensor):
        if value.numel() == 2:
            value = value.tolist()
        else:
            raise ValueError(f"{name} must contain exactly two integers")
    if isinstance(value, Sequence) and not isinstance(value, (str, bytes)):
        if len(value) != 2:
            raise ValueError(f"{name} must be an int or a pair of ints")
        a, b = int(value[0]), int(value[1])
    else:
        a = b = int(value)
    if a <= 0 or b <= 0:
        raise ValueError(f"{name} must be positive, got {(a, b)!r}")
    return a, b


def _padding_parts(
    padding: int | Sequence[int] | str,
) -> tuple[str, _PADS | None]:
    """Return ``("dynamic", None)`` for SAME or fixed ``(l, r, t, b)``."""

    if isinstance(padding, str):
        mode = padding.lower()
        if mode in {"same", "dynamic_same"}:
            return "same", None
        if mode in {"valid", "none"}:
            return "fixed", (0, 0, 0, 0)
        raise ValueError(f"unknown padding mode {padding!r}")

    if isinstance(padding, torch.Tensor):
        if padding.numel() == 4:
            padding = padding.tolist()
        elif padding.numel() == 2:
            padding = padding.tolist()
        else:
            raise ValueError("padding tensor must have two or four elements")

    if isinstance(padding, Sequence) and not isinstance(padding, (str, bytes)):
        if len(padding) == 2:
            top = bottom = int(padding[0])
            left = right = int(padding[1])
        elif len(padding) == 4:
            left, right, top, bottom = (int(v) for v in padding)
        else:
            raise ValueError("padding must be an int, pair, or 4-tuple")
    else:
        left = right = top = bottom = int(padding)

    if min(left, right, top, bottom) < 0:
        raise ValueError("padding cannot be negative")
    return "fixed", (left, right, top, bottom)


def _same_padding(
    height: int,
    width: int,
    kernel: _PAIR,
    stride: _PAIR,
    dilation: _PAIR,
) -> tuple[_PADS, _PAIR]:
    """PyTorch-style SAME padding for one sample.

    Output spatial dimensions are ``ceil(input / stride)``.  The total padding
    is split with the larger half at the bottom/right.
    """

    effective_h = dilation[0] * (kernel[0] - 1) + 1
    effective_w = dilation[1] * (kernel[1] - 1) + 1
    out_h = ceil(height / stride[0])
    out_w = ceil(width / stride[1])

    total_h = max((out_h - 1) * stride[0] + effective_h - height, 0)
    total_w = max((out_w - 1) * stride[1] + effective_w - width, 0)
    pad_top = total_h // 2
    pad_left = total_w // 2
    return (
        (pad_left, total_w - pad_left, pad_top, total_h - pad_top),
        (out_h, out_w),
    )


def conv_output_size(
    height: int,
    width: int,
    kernel_size: int | Sequence[int] = 3,
    stride: int | Sequence[int] = 1,
    padding: int | Sequence[int] | str = 0,
    dilation: int | Sequence[int] = 1,
) -> _PAIR:
    """Return the output H/W of a 2-D convolution."""

    kernel = _pair(kernel_size, "kernel_size")
    stride_hw = _pair(stride, "stride")
    dilation_hw = _pair(dilation, "dilation")
    mode, pads = _padding_parts(padding)
    if mode == "same":
        return _same_padding(height, width, kernel, stride_hw, dilation_hw)[1]

    assert pads is not None
    left, right, top, bottom = pads
    effective_h = dilation_hw[0] * (kernel[0] - 1) + 1
    effective_w = dilation_hw[1] * (kernel[1] - 1) + 1
    out_h = floor((height + top + bottom - effective_h) / stride_hw[0]) + 1
    out_w = floor((width + left + right - effective_w) / stride_hw[1]) + 1
    return max(out_h, 0), max(out_w, 0)


def _as_tensor_mask(
    valid_mask: torch.Tensor | Sequence[Any] | None,
    input: torch.Tensor,
    valid_sizes: torch.Tensor | Sequence[Sequence[int]] | None = None,
) -> torch.Tensor:
    """Normalize a mask to a boolean ``[N, 1, H, W]`` tensor."""

    n, _, height, width = input.shape
    device = input.device

    if valid_mask is None:
        if valid_sizes is None:
            return torch.ones((n, 1, height, width), dtype=torch.bool, device=device)
        sizes = torch.as_tensor(valid_sizes, dtype=torch.long, device=device)
        if sizes.shape != (n, 2):
            raise ValueError("valid_sizes must have shape [N, 2]")
        ys = torch.arange(height, device=device).view(1, height, 1)
        xs = torch.arange(width, device=device).view(1, 1, width)
        mask = (ys < sizes[:, 0].view(n, 1, 1)) & (
            xs < sizes[:, 1].view(n, 1, 1)
        )
        return mask.unsqueeze(1)

    if isinstance(valid_mask, torch.Tensor):
        mask = valid_mask.to(device=device, dtype=torch.bool)
    else:
        mask = torch.as_tensor(valid_mask, device=device, dtype=torch.bool)

    if mask.dim() == 2:
        mask = mask.unsqueeze(0).unsqueeze(0).expand(n, 1, height, width)
    elif mask.dim() == 3:
        if mask.shape[0] == n and mask.shape[1:] == (height, width):
            mask = mask.unsqueeze(1)
        elif mask.shape == (height, width):
            mask = mask.view(1, 1, height, width).expand(n, 1, height, width)
        else:
            raise ValueError("valid_mask must have shape [N,H,W]")
    elif mask.dim() == 4:
        if mask.shape[0] != n or mask.shape[-2:] != (height, width):
            raise ValueError("valid_mask spatial shape does not match input")
        if mask.shape[1] == 1:
            pass
        elif mask.shape[1] == input.shape[1]:
            mask = mask.any(dim=1, keepdim=True)
        else:
            raise ValueError("valid_mask channel count must be 1 or C")
    else:
        raise ValueError("valid_mask must be broadcastable to [N,1,H,W]")
    return mask.expand(n, 1, height, width)


def valid_extents(
    valid_mask: torch.Tensor | Sequence[Any] | None,
    input: torch.Tensor,
    valid_sizes: torch.Tensor | Sequence[Sequence[int]] | None = None,
) -> torch.Tensor:
    """Return per-sample valid ``(height, width)`` extents as ``[N,2]``.

    Masks with holes are treated as their tight bounding rectangle for spatial
    shape propagation; the holes themselves are still ignored by convolutions
    and by GroupNorm statistics.
    """

    mask = _as_tensor_mask(valid_mask, input, valid_sizes)
    n, _, height, width = mask.shape
    row_any = mask.any(dim=3).squeeze(1)  # N,H
    col_any = mask.any(dim=2).squeeze(1)  # N,W
    has_row = row_any.any(dim=1)
    has_col = col_any.any(dim=1)
    ys = torch.arange(height, device=mask.device).view(1, height)
    xs = torch.arange(width, device=mask.device).view(1, width)
    out_h = torch.where(
        has_row,
        (row_any.to(torch.long) * (ys + 1)).amax(dim=1),
        torch.zeros(n, dtype=torch.long, device=mask.device),
    )
    out_w = torch.where(
        has_col,
        (col_any.to(torch.long) * (xs + 1)).amax(dim=1),
        torch.zeros(n, dtype=torch.long, device=mask.device),
    )
    return torch.stack((out_h, out_w), dim=1)


def _output_extents(
    input_extents: torch.Tensor,
    kernel: _PAIR,
    stride: _PAIR,
    dilation: _PAIR,
    padding: int | Sequence[int] | str,
) -> tuple[torch.Tensor, str, _PADS | None]:
    n = input_extents.shape[0]
    mode, pads = _padding_parts(padding)
    result = torch.empty((n, 2), dtype=torch.long, device=input_extents.device)
    for i in range(n):
        height = int(input_extents[i, 0].item())
        width = int(input_extents[i, 1].item())
        if mode == "same":
            _, (out_h, out_w) = _same_padding(height, width, kernel, stride, dilation)
        else:
            assert pads is not None
            left, right, top, bottom = pads
            effective_h = dilation[0] * (kernel[0] - 1) + 1
            effective_w = dilation[1] * (kernel[1] - 1) + 1
            out_h = max(
                floor((height + top + bottom - effective_h) / stride[0]) + 1,
                0,
            )
            out_w = max(
                floor((width + left + right - effective_w) / stride[1]) + 1,
                0,
            )
        result[i, 0] = out_h
        result[i, 1] = out_w
    return result, mode, pads


def _sample_padding(
    mode: str,
    pads: _PADS | None,
    height: int,
    width: int,
    kernel: _PAIR,
    stride: _PAIR,
    dilation: _PAIR,
) -> _PADS:
    if mode == "same":
        return _same_padding(height, width, kernel, stride, dilation)[0]
    assert pads is not None
    return pads


def _extract_masked_region(
    input: torch.Tensor,
    mask: torch.Tensor,
    sample: int,
    y0: int,
    y1: int,
    x0: int,
    x1: int,
) -> torch.Tensor:
    """Copy global ``[y0,y1) x [x0,x1)`` for one sample, zeroing invalid data."""

    _, channels, height, width = input.shape
    if y1 < y0 or x1 < x0:
        raise ValueError("invalid extraction rectangle")
    out = input.new_zeros((1, channels, y1 - y0, x1 - x0))
    iy0 = max(y0, 0)
    iy1 = min(y1, height)
    ix0 = max(x0, 0)
    ix1 = min(x1, width)
    if iy1 <= iy0 or ix1 <= ix0:
        return out

    source = input[sample : sample + 1, :, iy0:iy1, ix0:ix1]
    source_mask = mask[sample : sample + 1, :, iy0:iy1, ix0:ix1]
    source = source * source_mask
    out[:, :, iy0 - y0 : iy1 - y0, ix0 - x0 : ix1 - x0] = source
    return out


def _grid_axis_edges(
    value: Sequence[Any],
    size: int,
    *,
    name: str,
) -> list[int]:
    values = list(value)
    if not values:
        raise ValueError(f"{name} cannot be empty")

    is_fraction = any(isinstance(v, float) for v in values)
    if is_fraction:
        edges = [int(round(float(v) * size)) for v in values]
    else:
        edges = [int(v) for v in values]
        if len(edges) > 1 and all(0 <= v <= 1 for v in edges) and edges[-1] == 1:
            # A short integer boundary list such as [0, 1] is ambiguous.  Treat
            # it as absolute coordinates; callers can use floats for fractions.
            pass

    if edges[0] != 0:
        edges.insert(0, 0)
    if edges[-1] != size:
        edges.append(size)
    edges = [min(max(v, 0), size) for v in edges]
    if any(b < a for a, b in zip(edges, edges[1:])):
        raise ValueError(f"{name} must be nondecreasing")
    return edges


def _uniform_edges(size: int, parts: int) -> list[int]:
    if parts <= 0:
        raise ValueError("grid partition count must be positive")
    return [(i * size) // parts for i in range(parts)] + [size]


def _rectangles_from_edges(
    rows: Sequence[int],
    cols: Sequence[int],
) -> list[_RECT]:
    return [
        (int(y0), int(y1), int(x0), int(x1))
        for y0, y1 in zip(rows, rows[1:])
        for x0, x1 in zip(cols, cols[1:])
    ]


def _parse_rect(item: Any) -> _RECT:
    if isinstance(item, dict):
        y0 = item.get("y0", item.get("top", item.get("row0")))
        y1 = item.get("y1", item.get("bottom", item.get("row1")))
        x0 = item.get("x0", item.get("left", item.get("col0")))
        x1 = item.get("x1", item.get("right", item.get("col1")))
        if None in (y0, y1, x0, x1):
            raise ValueError("tile dict needs y0/y1/x0/x1 or top/bottom/left/right")
        return int(y0), int(y1), int(x0), int(x1)
    if isinstance(item, Sequence) and not isinstance(item, (str, bytes)):
        if len(item) == 4:
            return tuple(int(v) for v in item)  # type: ignore[return-value]
    raise ValueError(f"cannot parse tile rectangle {item!r}")


def normalize_grid(
    grid: Any,
    height: int,
    width: int,
) -> list[_RECT]:
    """Normalize a 1-to-8-way uneven 2-D grid into a list of rectangles.

    Accepted forms include:

    * ``None``: one tile covering the complete domain.
    * ``int``: a strip partition along the longer axis.
    * ``(rows, cols)``: a uniform 2-D partition.
    * ``(row_edges, col_edges)``: uneven 2-D Cartesian partition.
    * a dict with ``row_edges``/``col_edges`` (or common aliases).
    * a list of explicit ``(y0, y1, x0, x1)`` rectangles.

    Duplicate adjacent edges deliberately create empty tiles.  Rectangles need
    not have equal width or height.  Boundaries are clipped to the domain.
    """

    if height < 0 or width < 0:
        raise ValueError("spatial sizes cannot be negative")
    if grid is None:
        return [(0, height, 0, width)]

    if isinstance(grid, dict):
        for tile_key in ("tiles", "partitions", "rectangles", "rects"):
            if tile_key in grid:
                return [_parse_rect(item) for item in grid[tile_key]]
        row_key = next(
            (
                key
                for key in ("row_edges", "rows", "row_splits", "y_edges", "y_splits")
                if key in grid
            ),
            None,
        )
        col_key = next(
            (
                key
                for key in ("col_edges", "cols", "col_splits", "x_edges", "x_splits")
                if key in grid
            ),
            None,
        )
        if row_key is None or col_key is None:
            raise ValueError("grid dict needs row and column boundary lists")
        row_value, col_value = grid[row_key], grid[col_key]
        rows = (
            _uniform_edges(height, int(row_value))
            if isinstance(row_value, int)
            else _grid_axis_edges(row_value, height, name="row edges")
        )
        cols = (
            _uniform_edges(width, int(col_value))
            if isinstance(col_value, int)
            else _grid_axis_edges(col_value, width, name="column edges")
        )
        return _rectangles_from_edges(rows, cols)

    if isinstance(grid, torch.Tensor):
        grid = grid.tolist()

    if isinstance(grid, int):
        if grid <= 0:
            raise ValueError("tile count must be positive")
        if height >= width:
            return _rectangles_from_edges(
                _uniform_edges(height, grid), [0, width]
            )
        return _rectangles_from_edges(
            [0, height], _uniform_edges(width, grid)
        )

    if isinstance(grid, Sequence) and not isinstance(grid, (str, bytes)):
        items = list(grid)
        if not items:
            raise ValueError("grid cannot be empty")

        # A pair of small integers: uniform row/column partition.
        if (
            len(items) == 2
            and all(isinstance(v, (int, torch.Tensor)) for v in items)
            and not isinstance(items[0], bool)
            and not isinstance(items[1], bool)
        ):
            rows_n, cols_n = int(items[0]), int(items[1])
            return _rectangles_from_edges(
                _uniform_edges(height, rows_n),
                _uniform_edges(width, cols_n),
            )

        # A pair of boundary sequences: uneven Cartesian grid.
        if (
            len(items) == 2
            and isinstance(items[0], Sequence)
            and isinstance(items[1], Sequence)
            and not isinstance(items[0], (str, bytes))
            and not isinstance(items[1], (str, bytes))
        ):
            rows = _grid_axis_edges(items[0], height, name="row edges")
            cols = _grid_axis_edges(items[1], width, name="column edges")
            return _rectangles_from_edges(rows, cols)

        # Explicit rectangle list.
        if all(isinstance(item, dict) for item in items):
            return [_parse_rect(item) for item in items]
        if all(
            isinstance(item, Sequence)
            and not isinstance(item, (str, bytes))
            and len(item) == 4
            for item in items
        ):
            return [_parse_rect(item) for item in items]

    raise TypeError(
        "unsupported grid description; use row/column edges or explicit rectangles"
    )


def _tile_bounds(
    rectangle: _RECT,
    height: int,
    width: int,
) -> _RECT:
    y0, y1, x0, x1 = rectangle
    return (
        min(max(int(y0), 0), height),
        min(max(int(y1), 0), height),
        min(max(int(x0), 0), width),
        min(max(int(x1), 0), width),
    )


def tiled_conv2d(
    input: torch.Tensor,
    weight: torch.Tensor,
    bias: torch.Tensor | None = None,
    stride: int | Sequence[int] = 1,
    padding: int | Sequence[int] | str = 0,
    dilation: int | Sequence[int] = 1,
    groups: int = 1,
    valid_mask: torch.Tensor | Sequence[Any] | None = None,
    grid: Any = None,
    *,
    mask: torch.Tensor | Sequence[Any] | None = None,
    tiles: Any = None,
    valid_sizes: torch.Tensor | Sequence[Sequence[int]] | None = None,
    return_mask: bool = False,
) -> torch.Tensor | tuple[torch.Tensor, torch.Tensor]:
    """Tiled ``conv2d`` with per-sample valid boundaries.

    Parameters follow ``torch.nn.functional.conv2d``.  ``grid`` describes a
    partition of the *convolution output* domain.  A tile only reads the halo
    required by its own output positions.  Values outside the per-sample valid
    mask are never read: they are replaced by zeros locally, which also makes
    their gradients exactly zero.

    If ``return_mask`` is true, returns ``(output, output_valid_mask)``.
    """

    if input.dim() != 4 or weight.dim() != 4:
        raise ValueError("input and weight must be 4-D NCHW/OIHW tensors")
    if mask is not None and valid_mask is not None:
        raise ValueError("pass only one of valid_mask and mask")
    if tiles is not None and grid is not None:
        raise ValueError("pass only one of grid and tiles")
    if mask is not None:
        valid_mask = mask
    if tiles is not None:
        grid = tiles
    if valid_sizes is not None and valid_mask is not None:
        raise ValueError("pass valid_mask or valid_sizes, not both")

    n, in_channels, height, width = input.shape
    out_channels, weight_in_channels, kernel_h, kernel_w = weight.shape
    if groups <= 0 or in_channels % groups != 0 or out_channels % groups != 0:
        raise ValueError("convolution groups must divide input and output channels")
    if weight_in_channels != in_channels // groups:
        raise ValueError("weight input-channel count does not match groups")
    if bias is not None and bias.shape != (out_channels,):
        raise ValueError("bias must have shape [out_channels]")

    stride_hw = _pair(stride, "stride")
    dilation_hw = _pair(dilation, "dilation")
    kernel_hw = (kernel_h, kernel_w)

    mask_tensor = _as_tensor_mask(valid_mask, input, valid_sizes)
    extents = valid_extents(mask_tensor, input)
    output_extents, pad_mode, fixed_pads = _output_extents(
        extents, kernel_hw, stride_hw, dilation_hw, padding
    )
    out_height = int(output_extents[:, 0].amax().item()) if n else 0
    out_width = int(output_extents[:, 1].amax().item()) if n else 0

    output = input.new_zeros((n, out_channels, out_height, out_width))
    rectangles = normalize_grid(grid, out_height, out_width)

    for rectangle in rectangles:
        y0, y1, x0, x1 = _tile_bounds(rectangle, out_height, out_width)
        if y0 >= y1 or x0 >= x1:
            continue
        for sample in range(n):
            sample_h = int(output_extents[sample, 0].item())
            sample_w = int(output_extents[sample, 1].item())
            ty0, ty1 = max(y0, 0), min(y1, sample_h)
            tx0, tx1 = max(x0, 0), min(x1, sample_w)
            if ty0 >= ty1 or tx0 >= tx1:
                continue

            source_h = int(extents[sample, 0].item())
            source_w = int(extents[sample, 1].item())
            left, right, top, bottom = _sample_padding(
                pad_mode,
                fixed_pads,
                source_h,
                source_w,
                kernel_hw,
                stride_hw,
                dilation_hw,
            )
            del right, bottom

            effective_h = dilation_hw[0] * (kernel_h - 1) + 1
            effective_w = dilation_hw[1] * (kernel_w - 1) + 1
            iy0 = ty0 * stride_hw[0] - top
            iy1 = (ty1 - 1) * stride_hw[0] + effective_h - top
            ix0 = tx0 * stride_hw[1] - left
            ix1 = (tx1 - 1) * stride_hw[1] + effective_w - left

            source = _extract_masked_region(
                input, mask_tensor, sample, iy0, iy1, ix0, ix1
            )
            tile = F.conv2d(
                source,
                weight,
                bias,
                stride=stride_hw,
                padding=0,
                dilation=dilation_hw,
                groups=groups,
            )
            output[
                sample : sample + 1, :, ty0:ty1, tx0:tx1
            ] = tile

    if return_mask:
        output_mask = torch.zeros(
            (n, 1, out_height, out_width), dtype=torch.bool, device=input.device
        )
        for sample in range(n):
            sample_h = int(output_extents[sample, 0].item())
            sample_w = int(output_extents[sample, 1].item())
            output_mask[sample, :, :sample_h, :sample_w] = True
        return output, output_mask
    return output


def _normalize_group_slice(
    values: torch.Tensor,
    mean: torch.Tensor,
    rstd: torch.Tensor,
    weight: torch.Tensor | None,
    bias: torch.Tensor | None,
    groups: int,
) -> torch.Tensor:
    """Apply per-sample GroupNorm statistics to one local tile."""

    n, channels, tile_h, tile_w = values.shape
    channels_per_group = channels // groups
    normalized = values.reshape(n, groups, channels_per_group, tile_h, tile_w)
    normalized = (
        normalized - mean.view(n, groups, 1, 1, 1)
    ) * rstd.view(n, groups, 1, 1, 1)
    if weight is not None:
        normalized = normalized * weight.view(1, groups, channels_per_group, 1, 1)
    if bias is not None:
        normalized = normalized + bias.view(1, groups, channels_per_group, 1, 1)
    return normalized.reshape(n, channels, tile_h, tile_w)


def _align_valid_tensor(
    source: torch.Tensor,
    source_mask: torch.Tensor,
    target: torch.Tensor,
    target_mask: torch.Tensor,
) -> torch.Tensor:
    """Crop/pad a projected shortcut to the target's per-sample valid grid."""

    n, channels = source.shape[:2]
    if source.shape[-2:] == target.shape[-2:]:
        return source
    source_extents = valid_extents(source_mask, source)
    target_extents = valid_extents(target_mask, target)
    output = target.new_zeros(target.shape)
    for sample in range(n):
        copy_h = min(
            int(source_extents[sample, 0].item()),
            int(target_extents[sample, 0].item()),
        )
        copy_w = min(
            int(source_extents[sample, 1].item()),
            int(target_extents[sample, 1].item()),
        )
        if copy_h <= 0 or copy_w <= 0:
            continue
        output[sample : sample + 1, :, :copy_h, :copy_w] = source[
            sample : sample + 1, :, :copy_h, :copy_w
        ]
    return output


def tiled_group_norm(
    input: torch.Tensor,
    num_groups: int | None = None,
    weight: torch.Tensor | None = None,
    bias: torch.Tensor | None = None,
    eps: float = 1e-5,
    valid_mask: torch.Tensor | Sequence[Any] | None = None,
    grid: Any = None,
    *,
    mask: torch.Tensor | Sequence[Any] | None = None,
    tiles: Any = None,
    valid_sizes: torch.Tensor | Sequence[Sequence[int]] | None = None,
    return_mask: bool = False,
    groups: int | None = None,
    gn_groups: int | None = None,
) -> torch.Tensor | tuple[torch.Tensor, torch.Tensor]:
    """Tiled masked GroupNorm.

    Mean and variance are accumulated from valid positions across all tiles,
    then the affine transform is applied tile-by-tile.  Thus a tile's peak
    working storage is proportional to its own area and channel count.
    """

    if input.dim() != 4:
        raise ValueError("input must be an NCHW tensor")
    if mask is not None and valid_mask is not None:
        raise ValueError("pass only one of valid_mask and mask")
    if tiles is not None and grid is not None:
        raise ValueError("pass only one of grid and tiles")
    if mask is not None:
        valid_mask = mask
    if tiles is not None:
        grid = tiles
    if valid_sizes is not None and valid_mask is not None:
        raise ValueError("pass valid_mask or valid_sizes, not both")

    if groups is not None:
        if num_groups is not None and num_groups != groups:
            raise ValueError("num_groups and groups disagree")
        num_groups = groups
    if gn_groups is not None:
        if num_groups is not None and num_groups != gn_groups:
            raise ValueError("num_groups and gn_groups disagree")
        num_groups = gn_groups
    if num_groups is None:
        raise ValueError("num_groups is required")

    n, channels, height, width = input.shape
    if num_groups <= 0 or channels % num_groups != 0:
        raise ValueError("num_groups must be positive and divide channels")
    if weight is not None and weight.shape != (channels,):
        raise ValueError("GroupNorm weight must have shape [C]")
    if bias is not None and bias.shape != (channels,):
        raise ValueError("GroupNorm bias must have shape [C]")

    mask_tensor = _as_tensor_mask(valid_mask, input, valid_sizes)
    rectangles = normalize_grid(grid, height, width)

    sums = input.new_zeros((n, num_groups))
    sum_squares = input.new_zeros((n, num_groups))
    counts = torch.zeros((n, 1), dtype=input.dtype, device=input.device)

    for rectangle in rectangles:
        y0, y1, x0, x1 = _tile_bounds(rectangle, height, width)
        if y0 >= y1 or x0 >= x1:
            continue
        values = input[:, :, y0:y1, x0:x1]
        tile_mask = mask_tensor[:, :, y0:y1, x0:x1]
        masked_values = values * tile_mask
        grouped = masked_values.reshape(n, num_groups, -1)
        sums = sums + grouped.sum(dim=2)
        sum_squares = sum_squares + (grouped * grouped).sum(dim=2)
        counts = counts + tile_mask.sum(dim=(1, 2, 3), keepdim=True).to(input.dtype)

    safe_counts = counts.clamp_min(1.0)
    mean = sums / safe_counts
    variance = sum_squares / safe_counts - mean * mean
    variance = variance.clamp_min(0.0)
    has_values = counts > 0
    mean = torch.where(has_values, mean, torch.zeros_like(mean))
    variance = torch.where(has_values, variance, torch.ones_like(variance))
    rstd = torch.rsqrt(variance + float(eps))

    output = input.new_zeros((n, channels, height, width))
    for rectangle in rectangles:
        y0, y1, x0, x1 = _tile_bounds(rectangle, height, width)
        if y0 >= y1 or x0 >= x1:
            continue
        values = input[:, :, y0:y1, x0:x1]
        tile_mask = mask_tensor[:, :, y0:y1, x0:x1]
        normalized = _normalize_group_slice(
            values, mean, rstd, weight, bias, num_groups
        )
        output[:, :, y0:y1, x0:x1] = normalized * tile_mask

    if return_mask:
        return output, mask_tensor
    return output


class SpatialGridConv2d(nn.Module):
    """Module form of :func:`tiled_conv2d`."""

    def __init__(
        self,
        in_channels: int,
        out_channels: int,
        kernel_size: int | Sequence[int] = 3,
        stride: int | Sequence[int] = 1,
        padding: int | Sequence[int] | str = 0,
        dilation: int | Sequence[int] = 1,
        groups: int = 1,
        bias: bool = True,
        device: torch.device | str | None = None,
        dtype: torch.dtype | None = None,
    ) -> None:
        super().__init__()
        if in_channels <= 0 or out_channels <= 0:
            raise ValueError("channel counts must be positive")
        if in_channels % groups != 0 or out_channels % groups != 0:
            raise ValueError("convolution groups must divide channel counts")
        self.in_channels = in_channels
        self.out_channels = out_channels
        self.kernel_size = _pair(kernel_size, "kernel_size")
        self.stride = _pair(stride, "stride")
        self.dilation = _pair(dilation, "dilation")
        self.padding = padding
        self.groups = groups

        factory_kwargs = {}
        if device is not None:
            factory_kwargs["device"] = device
        if dtype is not None:
            factory_kwargs["dtype"] = dtype
        self.weight = nn.Parameter(
            torch.empty(
                out_channels,
                in_channels // groups,
                self.kernel_size[0],
                self.kernel_size[1],
                **factory_kwargs,
            )
        )
        if bias:
            self.bias: nn.Parameter | None = nn.Parameter(
                torch.empty(out_channels, **factory_kwargs)
            )
        else:
            self.register_parameter("bias", None)
        self.reset_parameters()

    def reset_parameters(self) -> None:
        nn.init.kaiming_uniform_(self.weight, a=5 ** 0.5)
        if self.bias is not None:
            fan_in = self.weight.shape[1] * self.weight.shape[2] * self.weight.shape[3]
            bound = 1.0 / fan_in**0.5 if fan_in > 0 else 0.0
            nn.init.uniform_(self.bias, -bound, bound)

    def forward(
        self,
        input: torch.Tensor,
        valid_mask: torch.Tensor | Sequence[Any] | None = None,
        grid: Any = None,
        *,
        mask: torch.Tensor | Sequence[Any] | None = None,
        tiles: Any = None,
        valid_sizes: torch.Tensor | Sequence[Sequence[int]] | None = None,
        return_mask: bool = False,
    ) -> torch.Tensor | tuple[torch.Tensor, torch.Tensor]:
        return tiled_conv2d(
            input,
            self.weight,
            self.bias,
            stride=self.stride,
            padding=self.padding,
            dilation=self.dilation,
            groups=self.groups,
            valid_mask=valid_mask,
            grid=grid,
            mask=mask,
            tiles=tiles,
            valid_sizes=valid_sizes,
            return_mask=return_mask,
        )

    def extra_repr(self) -> str:
        return (
            f"in_channels={self.in_channels}, out_channels={self.out_channels}, "
            f"kernel_size={self.kernel_size}, stride={self.stride}, "
            f"padding={self.padding!r}, dilation={self.dilation}, "
            f"groups={self.groups}, bias={self.bias is not None}"
        )


class SpatialGridGroupNorm(nn.Module):
    """Module form of :func:`tiled_group_norm`."""

    def __init__(
        self,
        num_groups: int,
        num_channels: int,
        eps: float = 1e-5,
        affine: bool = True,
        device: torch.device | str | None = None,
        dtype: torch.dtype | None = None,
    ) -> None:
        super().__init__()
        if num_groups <= 0 or num_channels <= 0:
            raise ValueError("num_groups and num_channels must be positive")
        if num_channels % num_groups != 0:
            raise ValueError("num_groups must divide num_channels")
        self.num_groups = int(num_groups)
        self.num_channels = int(num_channels)
        self.eps = float(eps)
        self.affine = bool(affine)
        factory_kwargs = {}
        if device is not None:
            factory_kwargs["device"] = device
        if dtype is not None:
            factory_kwargs["dtype"] = dtype
        if self.affine:
            self.weight = nn.Parameter(torch.ones(num_channels, **factory_kwargs))
            self.bias = nn.Parameter(torch.zeros(num_channels, **factory_kwargs))
        else:
            self.register_parameter("weight", None)
            self.register_parameter("bias", None)

    def forward(
        self,
        input: torch.Tensor,
        valid_mask: torch.Tensor | Sequence[Any] | None = None,
        grid: Any = None,
        *,
        mask: torch.Tensor | Sequence[Any] | None = None,
        tiles: Any = None,
        valid_sizes: torch.Tensor | Sequence[Sequence[int]] | None = None,
        return_mask: bool = False,
    ) -> torch.Tensor | tuple[torch.Tensor, torch.Tensor]:
        return tiled_group_norm(
            input,
            self.num_groups,
            self.weight,
            self.bias,
            self.eps,
            valid_mask=valid_mask,
            grid=grid,
            mask=mask,
            tiles=tiles,
            valid_sizes=valid_sizes,
            return_mask=return_mask,
        )

    def extra_repr(self) -> str:
        return (
            f"num_groups={self.num_groups}, num_channels={self.num_channels}, "
            f"eps={self.eps}, affine={self.affine}"
        )


class SpatialGridBlock(nn.Module):
    """A tiled convolution -> GroupNorm block with an optional residual path.

    With ``residual=True`` and matching dimensions, the block computes

    ``output = input + norm(conv(input))``.

    ``activation`` may be ``None`` or the name of a simple elementwise
    activation (``"relu"``, ``"silu"``/``"swish"``, ``"gelu"``, ``"tanh"``).
    """

    def __init__(
        self,
        in_channels: int,
        out_channels: int | None = None,
        kernel_size: int | Sequence[int] = 3,
        stride: int | Sequence[int] = 1,
        padding: int | Sequence[int] | str = 0,
        dilation: int | Sequence[int] = 1,
        conv_groups: int = 1,
        num_groups: int = 1,
        eps: float = 1e-5,
        bias: bool = True,
        affine: bool = True,
        residual: bool = False,
        activation: str | None = None,
        device: torch.device | str | None = None,
        dtype: torch.dtype | None = None,
        *,
        groups: int | None = None,
        gn_groups: int | None = None,
        channel_groups: int | None = None,
        kernel: int | Sequence[int] | None = None,
        use_residual: bool | None = None,
    ) -> None:
        super().__init__()
        if kernel is not None:
            kernel_size = kernel
        if channel_groups is not None:
            conv_groups = channel_groups
        if groups is not None:
            if num_groups != 1 and num_groups != groups:
                raise ValueError("num_groups and groups disagree")
            num_groups = groups
        if gn_groups is not None:
            if num_groups != 1 and num_groups != gn_groups:
                raise ValueError("num_groups and gn_groups disagree")
            num_groups = gn_groups
        if use_residual is not None:
            residual = use_residual
        if out_channels is None:
            out_channels = in_channels
        self.conv = SpatialGridConv2d(
            in_channels,
            out_channels,
            kernel_size=kernel_size,
            stride=stride,
            padding=padding,
            dilation=dilation,
            groups=conv_groups,
            bias=bias,
            device=device,
            dtype=dtype,
        )
        self.norm = SpatialGridGroupNorm(
            num_groups,
            out_channels,
            eps=eps,
            affine=affine,
            device=device,
            dtype=dtype,
        )
        self.residual = bool(residual)
        self.shortcut: SpatialGridConv2d | None = None
        if self.residual and (
            in_channels != out_channels
            or _pair(stride, "stride") != (1, 1)
            or padding != "same"
        ):
            # A ResNet-style projection.  With the usual SAME/padded-odd-kernel
            # configurations its output grid matches the main convolution's
            # strided output grid; unusual fixed padding is aligned at runtime.
            self.shortcut = SpatialGridConv2d(
                in_channels,
                out_channels,
                kernel_size=1,
                stride=stride,
                padding=0,
                dilation=1,
                groups=conv_groups,
                bias=False,
                device=device,
                dtype=dtype,
            )
        self.activation = activation.lower() if isinstance(activation, str) else None

    @staticmethod
    def _activate(values: torch.Tensor, name: str | None) -> torch.Tensor:
        if name is None or name in {"none", "identity"}:
            return values
        if name == "relu":
            return F.relu(values)
        if name in {"silu", "swish"}:
            return F.silu(values)
        if name == "gelu":
            return F.gelu(values)
        if name == "tanh":
            return torch.tanh(values)
        raise ValueError(f"unsupported activation {name!r}")

    def forward(
        self,
        input: torch.Tensor,
        valid_mask: torch.Tensor | Sequence[Any] | None = None,
        grid: Any = None,
        *,
        mask: torch.Tensor | Sequence[Any] | None = None,
        tiles: Any = None,
        valid_sizes: torch.Tensor | Sequence[Sequence[int]] | None = None,
        return_mask: bool = False,
    ) -> torch.Tensor | tuple[torch.Tensor, torch.Tensor]:
        if mask is not None and valid_mask is not None:
            raise ValueError("pass only one of valid_mask and mask")
        if mask is not None:
            valid_mask = mask
        if tiles is not None and grid is not None:
            raise ValueError("pass only one of grid and tiles")
        if tiles is not None:
            grid = tiles

        convolved, output_mask = self.conv(
            input,
            valid_mask=valid_mask,
            grid=grid,
            valid_sizes=valid_sizes,
            return_mask=True,
        )
        normalized = self.norm(
            convolved, valid_mask=output_mask, grid=grid, return_mask=False
        )
        normalized = self._activate(normalized, self.activation)

        if self.residual:
            input_mask = _as_tensor_mask(valid_mask, input, valid_sizes)
            if (
                input.shape[1] == convolved.shape[1]
                and input.shape[-2:] == convolved.shape[-2:]
                and torch.equal(
                    valid_extents(input_mask, input), valid_extents(output_mask, convolved)
                )
            ):
                result = input * input_mask + normalized
            elif self.shortcut is not None:
                projected, projected_mask = self.shortcut(
                    input,
                    valid_mask=input_mask,
                    grid=grid,
                    return_mask=True,
                )
                projected = _align_valid_tensor(
                    projected,
                    projected_mask,
                    convolved,
                    output_mask,
                )
                result = projected + normalized
            else:
                raise ValueError(
                    "residual block cannot align its identity shortcut; use "
                    "matching spatial dimensions or enable a projection"
                )
        else:
            result = normalized

        if return_mask:
            return result, output_mask
        return result

    def extra_repr(self) -> str:
        return f"residual={self.residual}, activation={self.activation!r}"


def _make_block_from_config(
    config: dict[str, Any],
) -> SpatialGridBlock:
    values = dict(config)
    if "kernel" in values and "kernel_size" not in values:
        values["kernel_size"] = values.pop("kernel")
    if "groups" in values and "num_groups" not in values:
        values["num_groups"] = values.pop("groups")
    if "gn_groups" in values and "num_groups" not in values:
        values["num_groups"] = values.pop("gn_groups")
    if "channel_groups" in values and "conv_groups" not in values:
        values["conv_groups"] = values.pop("channel_groups")
    if "use_residual" in values and "residual" not in values:
        values["residual"] = values.pop("use_residual")
    if "out_channels" not in values and "in_channels" in values:
        values["out_channels"] = values["in_channels"]
    if "in_channels" not in values or "out_channels" not in values:
        raise ValueError("layer config needs in_channels and out_channels")
    return SpatialGridBlock(**values)


class SpatialGridNetwork(nn.Module):
    """Stack arbitrary tiled convolution/GroupNorm/residual blocks.

    ``layers`` may be a sequence of :class:`SpatialGridBlock` modules, a
    sequence of keyword-config dictionaries, or leave ``layers=None`` and use
    ``in_channels``/``out_channels``/``num_layers`` to build a homogeneous
    stack.  A single ``grid`` is normalized against each layer's own output
    domain; ``layer_grids`` can provide one description per layer.
    """

    def __init__(
        self,
        layers: Sequence[nn.Module | dict[str, Any]] | None = None,
        *,
        in_channels: int | None = None,
        out_channels: int | None = None,
        num_layers: int | None = None,
        kernel_size: int | Sequence[int] = 3,
        stride: int | Sequence[int] = 1,
        padding: int | Sequence[int] | str = 0,
        dilation: int | Sequence[int] = 1,
        conv_groups: int = 1,
        num_groups: int = 1,
        eps: float = 1e-5,
        residual: bool = False,
        activation: str | None = None,
        device: torch.device | str | None = None,
        dtype: torch.dtype | None = None,
    ) -> None:
        super().__init__()
        if layers is None:
            if in_channels is None or out_channels is None or num_layers is None:
                raise ValueError(
                    "provide layers, or in_channels/out_channels/num_layers"
                )
            if num_layers <= 0:
                raise ValueError("num_layers must be positive")
            layers = [
                dict(
                    in_channels=in_channels if index == 0 else out_channels,
                    out_channels=out_channels,
                    kernel_size=kernel_size,
                    stride=stride,
                    padding=padding,
                    dilation=dilation,
                    conv_groups=conv_groups,
                    num_groups=num_groups,
                    eps=eps,
                    residual=residual,
                    activation=activation,
                )
                for index in range(num_layers)
            ]
        modules: list[nn.Module] = []
        for layer in layers:
            if isinstance(layer, nn.Module):
                modules.append(layer)
            elif isinstance(layer, dict):
                modules.append(_make_block_from_config(layer))
            else:
                raise TypeError("layers must contain modules or dict configs")
        self.layers = nn.ModuleList(modules)

    def forward(
        self,
        input: torch.Tensor,
        valid_mask: torch.Tensor | Sequence[Any] | None = None,
        grid: Any = None,
        *,
        mask: torch.Tensor | Sequence[Any] | None = None,
        tiles: Any = None,
        valid_sizes: torch.Tensor | Sequence[Sequence[int]] | None = None,
        layer_grids: Sequence[Any] | None = None,
        return_mask: bool = False,
    ) -> torch.Tensor | tuple[torch.Tensor, torch.Tensor]:
        if mask is not None and valid_mask is not None:
            raise ValueError("pass only one of valid_mask and mask")
        if mask is not None:
            valid_mask = mask
        if tiles is not None and grid is not None:
            raise ValueError("pass only one of grid and tiles")
        if tiles is not None:
            grid = tiles
        if layer_grids is not None and len(layer_grids) != len(self.layers):
            raise ValueError("layer_grids must have one entry per layer")

        current = input
        current_mask = _as_tensor_mask(valid_mask, input, valid_sizes)
        for index, layer in enumerate(self.layers):
            current_grid = (
                grid if layer_grids is None else layer_grids[index]
            )
            if isinstance(layer, SpatialGridBlock):
                current, current_mask = layer(
                    current,
                    valid_mask=current_mask,
                    grid=current_grid,
                    return_mask=True,
                )
            else:
                result = layer(
                    current,
                    valid_mask=current_mask,
                    grid=current_grid,
                    return_mask=True,
                )
                if isinstance(result, tuple):
                    current, current_mask = result
                else:
                    current = result

        if return_mask:
            return current, current_mask
        return current


# Stable alternative spellings for callers that use tiling/distribution terms.
TiledConv2d = SpatialGridConv2d
TiledGroupNorm = SpatialGridGroupNorm
GridConv2d = SpatialGridConv2d
GridGroupNorm = SpatialGridGroupNorm
DistributedConv2d = SpatialGridConv2d
DistributedGroupNorm = SpatialGridGroupNorm
TiledConvGroupNorm = SpatialGridBlock
SpatialGridConvGroupNorm = SpatialGridBlock
SpatialGridConvNorm2d = SpatialGridBlock
SpatialGridResidualBlock = SpatialGridBlock
TiledResidualBlock = SpatialGridBlock
GridResidualBlock = SpatialGridBlock
TiledSpatialNetwork = SpatialGridNetwork
GridConvGroupNormNetwork = SpatialGridNetwork
DistributedConvGroupNormNetwork = SpatialGridNetwork
grid_conv2d = tiled_conv2d
spatial_grid_conv2d = tiled_conv2d
grid_group_norm = tiled_group_norm
spatial_grid_group_norm = tiled_group_norm
