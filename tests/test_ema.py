import pytest
import torch
import torch.nn as nn

from shadow_gsb.clock import DecayWarmupConfig, OptimizerStepClock
from shadow_gsb.ema import ShadowEMA


def test_ema_update_math():
    model = nn.Linear(2, 1, bias=False)
    with torch.no_grad():
        model.weight.fill_(1.0)
    ema = ShadowEMA(model, DecayWarmupConfig(mode="constant", decay_max=0.9))
    assert torch.allclose(ema.shadow["weight"], torch.ones(1, 2))

    with torch.no_grad():
        model.weight.fill_(2.0)
    decay = ema.update(model, step=1, decay=0.9)
    assert decay == 0.9
    expected = 0.9 * 1.0 + 0.1 * 2.0
    assert torch.allclose(ema.shadow["weight"], torch.full((1, 2), expected), atol=1e-12)


def test_ema_uses_clock_schedule_and_never_advances_on_empty():
    model = nn.Linear(3, 1, bias=False)
    ema = ShadowEMA(model, DecayWarmupConfig(
        mode="linear", decay_start=0.0, decay_max=0.9, warmup_steps=2
    ))
    clock = OptimizerStepClock()
    initial_shadow = ema.shadow["weight"].clone()

    # Empty window: no clock advance, no EMA update.
    clock.note_empty_window()
    assert clock.step == 0
    assert torch.equal(ema.shadow["weight"], initial_shadow)

    clock.advance()
    decay = ema.update(model, clock.step)
    assert decay == pytest.approx(0.45)  # 0.9 * 1/2


def test_ema_state_roundtrip():
    model = nn.Sequential(nn.Linear(4, 3), nn.ReLU(), nn.Linear(3, 1))
    ema = ShadowEMA(model, DecayWarmupConfig(mode="linear", warmup_steps=5, decay_max=0.99))
    with torch.no_grad():
        for parameter in model.parameters():
            parameter.add_(0.1)
    ema.update(model, step=3)
    state = ema.state_dict()

    restored = ShadowEMA()
    restored.load_state_dict(state)
    assert restored.schedule.config == ema.config
    for name, tensor in ema.shadow.items():
        assert torch.equal(restored.shadow[name], tensor)


def test_ema_copy_shadow_to_model():
    model = nn.Linear(2, 2)
    ema = ShadowEMA(model)
    with torch.no_grad():
        for tensor in ema.shadow.values():
            tensor.fill_(7.0)
    ema.copy_shadow_to_model(model)
    for parameter in model.parameters():
        assert torch.allclose(parameter, torch.full_like(parameter, 7.0))

