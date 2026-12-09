"""Shared per-window execution: aggregate -> apply -> clock -> EMA.

Both the reordering coordinator and the single-copy continuous reference call
:func:`execute_window`, so the only difference between the two paths is the
order in which records arrive and how windows are reassembled -- never the
numerical update semantics.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any

import torch.nn as nn

from .aggregate import AggregationInfo, aggregate_window_gradients, bind_gradients_to_model, gradient_max_abs
from .clock import OptimizerStepClock
from .ema import ShadowEMA
from .records import GradientDict, MicroBatch


@dataclass
class StepOutcome:
    kind: str  # "optimizer_step" | "empty_window"
    window_id: int | None
    step: int
    decay: float | None
    n_valid: int
    n_bad: int
    total_weight: float
    grad_max_abs: float = 0.0
    empty_reason: str | None = None
    info: AggregationInfo | None = field(default=None, repr=False)
    gradients: GradientDict | None = field(default=None, repr=False, compare=False)

    def to_dict(self) -> dict[str, Any]:
        return {
            "kind": self.kind,
            "window_id": self.window_id,
            "step": self.step,
            "decay": self.decay,
            "n_valid": self.n_valid,
            "n_bad": self.n_bad,
            "total_weight": self.total_weight,
            "grad_max_abs": self.grad_max_abs,
            "empty_reason": self.empty_reason,
        }


def execute_window(
    records: list[MicroBatch],
    *,
    weight_mode: str,
    clock: OptimizerStepClock,
    ema: ShadowEMA | None = None,
    model: nn.Module | None = None,
    optimizer: Any | None = None,
    window_id: int | None = None,
    zero_grad_after_step: bool = True,
) -> StepOutcome:
    """Process one reassembled canonical window.

    Contract:
      * A window with no usable valid microbatch is an *empty step*: the clock
        is not advanced, the EMA is not updated and no optimizer call happens.
      * Otherwise gradients are globally weight-normalized, bound to the model,
        the optimizer takes exactly one step, the clock advances once and the
        shadow EMA updates with the decay for the new clock value.
    """
    gradients, info = aggregate_window_gradients(
        records, weight_mode=weight_mode, window_id=window_id
    )

    if gradients is None:
        clock.note_empty_window()
        reason = "all_bad" if info.valid_count == 0 else "zero_effective_weight"
        return StepOutcome(
            kind="empty_window",
            window_id=info.window_id,
            step=clock.step,
            decay=None,
            n_valid=info.valid_count,
            n_bad=info.bad_count,
            total_weight=info.total_weight,
            empty_reason=reason,
            info=info,
        )

    grad_norm = gradient_max_abs(gradients)

    if model is not None:
        bind_gradients_to_model(model, gradients)
        if optimizer is not None:
            optimizer.step()
            if zero_grad_after_step:
                optimizer.zero_grad(set_to_none=True)

    new_step = clock.advance()

    decay: float | None = None
    if ema is not None and model is not None:
        decay = ema.update(model, new_step)
    elif ema is not None:
        decay = ema.schedule.decay_at(new_step)

    return StepOutcome(
        kind="optimizer_step",
        window_id=info.window_id,
        step=new_step,
        decay=decay,
        n_valid=info.valid_count,
        n_bad=info.bad_count,
        total_weight=info.total_weight,
        grad_max_abs=grad_norm,
        info=info,
        gradients=gradients,
    )
