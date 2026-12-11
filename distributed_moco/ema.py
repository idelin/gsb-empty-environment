"""Exponential moving average for MoCo momentum encoders."""

from __future__ import annotations

from typing import Any, Optional

import torch
from torch import nn

from ._distributed import _unwrap_module


def _resolve_decay(momentum: Optional[float], decay: Optional[float], m: Optional[float]) -> float:
    values = [value for value in (momentum, decay, m) if value is not None]
    if not values:
        return 0.999
    first = float(values[0])
    for value in values[1:]:
        if float(value) != first:
            raise ValueError("momentum/decay/m aliases disagree")
    if not 0.0 <= first <= 1.0:
        raise ValueError("momentum must lie in [0, 1]")
    return first


@torch.no_grad()
def update_momentum_encoder(
    momentum_encoder: Optional[nn.Module] = None,
    online_encoder: Optional[nn.Module] = None,
    momentum: Optional[float] = None,
    *,
    decay: Optional[float] = None,
    m: Optional[float] = None,
    target: Optional[nn.Module] = None,
    source: Optional[nn.Module] = None,
    ema_buffers: bool = False,
) -> None:
    """Update ``momentum_encoder`` from ``online_encoder`` in place.

    The positional order is ``(target, source)``.  ``target``/``source`` and
    ``decay``/``m`` keyword aliases are accepted to make migration from other
    MoCo implementations straightforward.
    """

    if target is not None:
        momentum_encoder = target
    if source is not None:
        online_encoder = source
    if momentum_encoder is None or online_encoder is None:
        raise TypeError("both momentum_encoder (target) and online_encoder (source) are required")
    decay_value = _resolve_decay(momentum, decay, m)
    target_module = _unwrap_module(momentum_encoder)
    source_module = _unwrap_module(online_encoder)

    target_parameters = list(target_module.parameters())
    source_parameters = list(source_module.parameters())
    if len(target_parameters) != len(source_parameters):
        raise ValueError("online and momentum encoders have different parameter counts")
    for target_parameter, source_parameter in zip(target_parameters, source_parameters):
        if target_parameter.shape != source_parameter.shape:
            raise ValueError("online and momentum encoder parameter shapes do not match")
        if target_parameter.is_floating_point() or target_parameter.is_complex():
            target_parameter.mul_(decay_value).add_(
                source_parameter.detach(),
                alpha=1.0 - decay_value,
            )
        else:
            target_parameter.copy_(source_parameter.detach())

    if not ema_buffers:
        return
    target_buffers = dict(target_module.named_buffers())
    source_buffers = dict(source_module.named_buffers())
    for name, target_buffer in target_buffers.items():
        source_buffer = source_buffers.get(name)
        if source_buffer is None or target_buffer.shape != source_buffer.shape:
            continue
        if target_buffer.is_floating_point() or target_buffer.is_complex():
            target_buffer.mul_(decay_value).add_(
                source_buffer.detach().to(target_buffer.dtype),
                alpha=1.0 - decay_value,
            )
        else:
            target_buffer.copy_(source_buffer.detach())


def ema_update(
    momentum_encoder: Optional[nn.Module] = None,
    online_encoder: Optional[nn.Module] = None,
    decay: Optional[float] = None,
    **kwargs: Any,
) -> None:
    """Alias using EMA terminology."""

    update_momentum_encoder(
        momentum_encoder,
        online_encoder,
        decay=decay,
        **kwargs,
    )


momentum_update = ema_update


class MomentumEncoderUpdater:
    """Reusable in-place EMA updater."""

    def __init__(self, momentum: float = 0.999, *, ema_buffers: bool = False):
        self.momentum = float(momentum)
        if not 0.0 <= self.momentum <= 1.0:
            raise ValueError("momentum must lie in [0, 1]")
        self.ema_buffers = bool(ema_buffers)

    def update(
        self,
        momentum_encoder: nn.Module,
        online_encoder: nn.Module,
    ) -> None:
        update_momentum_encoder(
            momentum_encoder,
            online_encoder,
            momentum=self.momentum,
            ema_buffers=self.ema_buffers,
        )

    __call__ = update
    step = update


__all__ = [
    "MomentumEncoderUpdater",
    "ema_update",
    "momentum_update",
    "update_momentum_encoder",
]
