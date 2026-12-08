# Grouped FakeQuant / Calibration Alignment

CPU-PyTorch helpers for deterministic grouped fake quantization in QAT. The
package supports symmetric and affine (asymmetric) groups, STE straight-through
gradients, padded shards, non-divisible group boundaries, and mergeable
multi-replica calibration statistics.

## Quick start

```python
import torch
from grouped_fake_quant import (
    CalibrationCoordinator,
    apply_qparams,
    calibrate_grouped,
    grouped_fake_quantize,
)

x = torch.randn(8, 16)

# Symmetric per-group fake quantization (STE is enabled by default).
fake = grouped_fake_quantize(x, group_size=4, symmetric=True)

# Asymmetric grouped calibration: scale and integer zero point.
params = calibrate_grouped(x, group_size=4, symmetric=False)
fake = apply_qparams(x, params)
```

## Deterministic shard calibration

Padding must be marked with a boolean mask or with valid lengths. A real
all-zero group has `count > 0` and is retained; a fully padded tail group has
`count == 0` and is removed.

```python
global_x = torch.randn(4, 36)
group_size = 8

shard_a = torch.cat([global_x[0:2], torch.zeros(2, 4)], dim=1)
shard_b = torch.cat([global_x[2:4], torch.zeros(2, 4)], dim=1)
mask_a = torch.tensor([True] * 36 + [False] * 4)
mask_b = torch.tensor([True] * 36 + [False] * 4)

coordinator = CalibrationCoordinator(group_size=group_size)
coordinator.add(shard_a, mask=mask_a)
coordinator.add(shard_b, mask=mask_b)

global_params = calibrate_grouped(global_x, group_size=group_size)
aligned_params = coordinator.qparams()

assert torch.equal(global_params.scale, aligned_params.scale)
assert torch.equal(global_params.zero_point, aligned_params.zero_point)

fake_a = coordinator.fake_quantize(shard_a, mask=mask_a)
fake_b = coordinator.fake_quantize(shard_b, mask=mask_b)
```

## Stability rules

- Calibration statistics are `min`, `max`, and `count` reductions. They merge
  with `min`/`max` and integer addition, so synchronization is independent of
  shard order, shard size, and padding ratio.
- Group parameters are computed only from merged statistics and use a canonical
  fallback (`scale=1`, `zero_point=0`) for empty and all-zero groups.
- `stable_round` treats values within `tie_eps` of a half-grid point as exact
  ties and applies one deterministic tie rule. This prevents ULP-level
  reduction-order differences from flipping elements in opposite directions.
- Lower/upper clamp masks are computed from the rounded grid before clamping
  and are always zero at padded positions. Valid-region masks are therefore
  identical after shard reassembly.
- `GroupedQParams` supports both `symmetric=True` and affine
  (`symmetric=False`) schemes and custom `quant_min` / `quant_max`.

## Main API

- `grouped_fake_quantize(x, group_size=..., symmetric=..., ...)` returns the
  fake-quantized tensor; `return_result=True` also exposes the integer grid,
  qparams, valid mask, and boundary clamp masks.
- `calibrate_grouped(...)` returns `GroupedQParams` (unpackable as
  `scale, zero_point = calibrate_grouped(...)`).
- `GroupedMinMaxObserver` / `CalibrationCoordinator` accumulate multiple data
  paths and merge states with `merge_states` or `merge_observers`.
- `GroupedFakeQuant` is an `nn.Module` wrapper.
- `synchronize_state` / `synchronize_observer` all-reduce statistics when
  `torch.distributed` is initialized.

By default, calibration reduces statistics across leading dimensions
(channel-observer behavior). Use `reduce_dims=None` to keep independent
parameters for each leading row.

The package is also importable as `qat`, `qat_alignment`,
`grouped_quantization`, or `w09_2fe27ba55d`.
