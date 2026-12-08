"""Sequential reference network and numerical equivalence helpers.

The acceptance criterion is that the interleaved pipeline's aggregated loss and
every layer's gradients match a plain sequential ("serial") equivalent network
within one part per million.  This module builds that reference from the *same*
layer factories and provides the comparison routine.
"""

from __future__ import annotations

from typing import Callable, Dict, List, Sequence, Tuple

import torch
import torch.nn as nn


def build_sequential(layer_factory: Callable[[int], nn.Module], num_layers: int) -> nn.Sequential:
    """Build the serial network from the same factory used for the chunks."""
    return nn.Sequential(*[layer_factory(i) for i in range(num_layers)])


def run_sequential(
    model: nn.Sequential,
    inputs: Sequence[torch.Tensor],
    targets: Sequence[torch.Tensor],
    loss_fn,
) -> Tuple[torch.Tensor, Dict[nn.Parameter, torch.Tensor]]:
    """Run microbatches serially, accumulating gradients exactly like the engine.

    Returns the mean per-microbatch loss and a detached parameter->grad map.
    """
    model.zero_grad(set_to_none=True)
    losses = []
    for x, y in zip(inputs, targets):
        out = model(x)
        loss = loss_fn(out, y)
        losses.append(loss.detach())
        loss.backward()
    total = torch.stack(losses).mean()
    grads = {p: (p.grad.detach().clone() if p.grad is not None else None) for p in model.parameters()}
    return total, grads


def compare_gradients(
    reference: Dict[nn.Parameter, torch.Tensor],
    pipeline_params: Sequence[nn.Parameter],
    rtol: float = 1e-6,
    atol: float = 1e-8,
) -> Dict[str, float]:
    """Compare reference grads positionally against pipeline chunk parameters.

    Pipeline chunks and the sequential network are constructed from identical
    layer factories in identical order, so parameter order matches one-to-one.
    Returns a dict of error statistics; raises ``AssertionError`` if the
    relative difference exceeds ``rtol`` for any parameter.
    """
    ref_items = list(reference.items())
    if len(ref_items) != len(pipeline_params):
        raise AssertionError(
            f"parameter count mismatch: reference {len(ref_items)} vs pipeline {len(pipeline_params)}"
        )
    max_rel = 0.0
    max_abs = 0.0
    for (ref_param, ref_grad), pipe_param in zip(ref_items, pipeline_params):
        if ref_grad is None or pipe_param.grad is None:
            if ref_grad is not pipe_param.grad:
                raise AssertionError("gradient presence mismatch")
            continue
        if ref_grad.shape != pipe_param.grad.shape:
            raise AssertionError(
                f"gradient shape mismatch {ref_grad.shape} vs {pipe_param.grad.shape}"
            )
        abs_diff = (ref_grad - pipe_param.grad.detach()).abs().max().item()
        denom = max(ref_grad.abs().max().item(), 1e-12)
        rel_diff = abs_diff / denom
        max_abs = max(max_abs, abs_diff)
        max_rel = max(max_rel, rel_diff)
        if rel_diff > rtol and abs_diff > atol:
            raise AssertionError(
                f"gradient mismatch: max abs diff {abs_diff:.3e}, rel {rel_diff:.3e} "
                f"exceeds rtol={rtol}"
            )
    return {"max_abs_diff": max_abs, "max_rel_diff": max_rel}


def relative_loss_error(reference_loss: torch.Tensor, pipeline_loss: torch.Tensor) -> float:
    ref = float(reference_loss)
    denom = max(abs(ref), 1e-12)
    return abs(ref - float(pipeline_loss)) / denom
