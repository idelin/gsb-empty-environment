# Tiled spatial convolution and GroupNorm

`spatial_grid_conv.py` is a self-contained, CPU-PyTorch training module for
masked variable-resolution 2-D features split over an uneven 1-to-8-way
rectangular grid.  `solution.py` re-exports the same public API.

The implementation has no dependency beyond PyTorch and the Python standard
library.  It supports arbitrary layer stacks, independent kernel sizes,
per-axis stride/dilation, convolution groups, GroupNorm groups, per-sample
valid masks or valid sizes, and tiling with empty or tiny tiles.

## Functional API

```python
import torch
from spatial_grid_conv import tiled_conv2d, tiled_group_norm

x = torch.randn(2, 8, 37, 53, dtype=torch.float64)
valid = torch.zeros(2, 37, 53, dtype=torch.bool)
valid[0, :31, :47] = True
valid[1, :37, :53] = True

weight = torch.randn(12, 8, 3, 5, dtype=torch.float64)
bias = torch.randn(12, dtype=torch.float64)
grid = {
    "row_edges": [0, 7, 19, 37],
    "col_edges": [0, 2, 11, 29, 44, 53],
}

y, y_valid = tiled_conv2d(
    x,
    weight,
    bias,
    stride=(2, 1),       # tuple order is (height, width)
    padding="same",
    dilation=(1, 3),
    valid_mask=valid,
    grid=grid,
    return_mask=True,
)

gamma = torch.randn(12, dtype=torch.float64)
beta = torch.randn(12, dtype=torch.float64)
z = tiled_group_norm(y, 4, gamma, beta, valid_mask=y_valid, grid=grid)
```

`grid` may be a uniform `(rows, columns)` pair, a pair of uneven row/column
boundary lists, a dict with `row_edges`/`col_edges`, or an explicit list of
`(y0, y1, x0, x1)` rectangles.  Duplicate edges create empty tiles.
Boundaries are in the output domain of that operation.

Padding modes are `"same"`, `"valid"`, an integer, a `(height, width)` pair,
or the PyTorch-style `(left, right, top, bottom)` 4-tuple.

## Module API

```python
from spatial_grid_conv import SpatialGridNetwork

layers = [
    {
        "in_channels": 8,
        "out_channels": 16,
        "kernel_size": (3, 5),
        "stride": (1, 2),
        "padding": "same",
        "dilation": (1, 2),
        "conv_groups": 1,
        "num_groups": 4,       # GroupNorm groups; "groups" is an alias
        "residual": False,
    },
    {
        "in_channels": 16,
        "out_channels": 16,
        "kernel_size": 3,
        "padding": "same",
        "dilation": (2, 2),
        "num_groups": 8,
        "residual": True,
    },
]

model = SpatialGridNetwork(layers)
out = model(x, valid_mask=valid, grid=grid)
out.square().sum().backward()
```

Use `SpatialGridConv2d`, `SpatialGridGroupNorm`, and `SpatialGridBlock`
directly for individual layers.  A block with `residual=True` computes
`input + norm(conv(input))`; strided or channel-changing residuals use a
1x1 tiled projection.

## Alignment properties

* Every output tile is computed independently, reading only its exact
  receptive-field halo.  Multi-layer dilation and diagonal-corner reach are
  therefore exact rather than relying on fixed one-layer halos.
* Input pixels outside a sample's valid mask are replaced by zeros inside each
  local source.  They neither affect valid outputs nor receive gradient.
* GroupNorm statistics aggregate over all valid positions and all tiles before
  the per-tile affine transform.  Its backward graph includes the global
  mean/variance coupling.
* All local temporaries have size proportional to the tile area, channels,
  kernel support, and stride; none is sized by the global image area.  The
  returned activation and standard autograd saved tensors are ordinary model
  activations, not per-tile scratch buffers.

For numerical comparisons, use `torch.float64` and compare the full valid
activation and `.grad` fields.  The implementation follows PyTorch convolution
and biased GroupNorm semantics; the test suite checks both forward values and
all input/weight/bias/GroupNorm affine gradients.
