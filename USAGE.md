# Cross-shard SelectiveSSM scan

`cross_shard_ssm.py` is an importable PyTorch module for packed, unequal-length
SelectiveSSM sequences split into 2–8 or more time shards. It supports sample
boundary resets, uneven shard lengths, zero-valid padding shards, one-step
shards, extreme decay ranges, full first-order gradients, and microbatch
gradient accumulation.

## Run acceptance checks

```bash
python -m pytest tests -q
python verify_acceptance.py
# or:
./run_checks.sh
```

`verify_acceptance.py` compares the sharded implementation with an independent
single-path sequential scan for every shard count from 2 through 8, in both
`float64` and `float32`, plus an extreme-decay/padding case and a 4000-step
forward+backward benchmark. It writes `acceptance_report.json`.

## High-level SelectiveSSM API

For time-first tensors `x: (T, D)`, `delta: (T, D)`, `B: (T, N)`,
`C: (T, N)`, and `gate: (T, D)`:

```python
import torch
import torch.nn.functional as F
from cross_shard_ssm import cross_shard_scan

T, D, N = 128, 8, 16
x = torch.randn(T, D, requires_grad=True)
delta = torch.randn(T, D, requires_grad=True)
A_log = torch.rand(D, N, requires_grad=True).log()
B = torch.randn(T, N, requires_grad=True)
C = torch.randn(T, N, requires_grad=True)
gate_logits = torch.randn(T, D, requires_grad=True)
D_skip = torch.ones(D, requires_grad=True)

result = cross_shard_scan(
    x,
    delta,
    A_log=A_log,
    B=B,
    C=C,
    gate=gate_logits,
    D=D_skip,
    gate_activation="silu",
    sample_lengths=[40, 35, 53],
    shard_lengths=[1, 19, 31, 17, 40, 20],
    time_dim=0,
)

outputs, final_state = result.outputs, result.final_state
loss = outputs.pow(2).mean() + final_state.pow(2).mean()
grads = torch.autograd.grad(
    loss, [x, delta, A_log, B, C, gate_logits, D_skip]
)
```

For common batch-first tensors `(B, T, ...)`, pass `time_dim=1` (or leave
`time_dim="auto"`, which selects dimension 1 for 3-D inputs).

## Pre-discretized recurrence

Use `cross_shard_state_scan` when the engine already has time-varying decay and
drive tensors:

```python
from cross_shard_ssm import cross_shard_state_scan

result = cross_shard_state_scan(
    decay,          # (T, D, N), values in [0, 1]
    drive,          # (T, D, N)
    readout=C.unsqueeze(-2),  # broadcast with state and summed over N
    gate=gate,     # optional final multiplier
    skip=skip,     # optional time-dependent additive term
    shard_lengths=[...],
    sample_lengths=[...],
    valid_mask=mask,            # False marks invalid/padding tokens
    scan_impl="auto",           # exact for short runs; blocked tree for long runs
)
```

`scan_shard` runs one local slice with leading time order and is the natural
worker entry point for an external shard executor. `ShardPlan` and
`build_shard_plan` validate contiguous bounds and reset positions.

## Microbatch accumulation

```python
from cross_shard_ssm import MicroBatchGradientAccumulator

accumulator = MicroBatchGradientAccumulator(
    parameters=model.parameters(), optimizer=optimizer, accumulation_steps=4
)
for microbatch in microbatches:
    result = model(microbatch.x, microbatch.delta, microbatch.B, microbatch.C)
    loss = result.outputs.mean()
    accumulator.accumulate(loss)
    accumulator.maybe_step()
```

## Numerical and performance design

- Reset positions split the recurrence before the reset step; reset runs start
  from a constant zero state, so gradients do not cross sample boundaries.
- Shard carry is propagated in global time order while each shard uses a
  blocked associative prefix kernel.
- The fast scan uses a custom autograd function whose backward is the exact
  reverse adjoint recurrence, preserving parameter-gradient semantics.
- Discretization clamps the log-transition at zero and uses stable
  `exp(softplus(...))` evaluation; the scan itself uses only multiply/add
  associative composition and has no division by tiny prefix products.
- Per-shard saved state and temporary buffers scale with the local slice
  length; the 4000-step benchmark compares the full forward+backward cost
  against `serial_selective_scan`, a direct frame loop.

Compatibility re-exports are available from `cross_shard.py`, `ssm_scan.py`,
and `solution.py`.
