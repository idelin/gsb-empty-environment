import math

import pytest

from shadow_gsb.clock import DecayWarmup, DecayWarmupConfig, OptimizerStepClock
from shadow_gsb.errors import ConfigurationError


def test_clock_only_advances_on_effective_steps():
    clock = OptimizerStepClock()
    assert clock.step == 0
    assert clock.empty_windows == 0

    clock.note_empty_window()
    clock.note_empty_window()
    assert clock.step == 0
    assert clock.empty_windows == 2

    assert clock.advance() == 1
    assert clock.advance(3) == 4
    assert clock.empty_windows == 2


def test_clock_rejects_bad_advances():
    clock = OptimizerStepClock()
    with pytest.raises(ConfigurationError):
        clock.advance(0)
    with pytest.raises(ConfigurationError):
        clock.advance(-1)
    with pytest.raises(ConfigurationError):
        clock.advance(True)  # bool is not a valid count


def test_linear_warmup_matches_formula_and_is_monotonic():
    cfg = DecayWarmupConfig(
        mode="linear", decay_start=0.0, decay_max=0.99, warmup_steps=8
    )
    schedule = DecayWarmup(cfg)
    values = schedule.values(10)

    expected = [0.99 * min(1.0, step / 8) for step in range(1, 11)]
    assert values == pytest.approx(expected, rel=0.0, abs=1e-15)
    for previous, current in zip(values, values[1:]):
        assert current >= previous
    assert values[7] == pytest.approx(0.99)
    assert values[8] == pytest.approx(0.99)
    assert values[-1] == 0.99


def test_linear_warmup_with_nonzero_start():
    schedule = DecayWarmup(
        DecayWarmupConfig(mode="linear", decay_start=0.9, decay_max=0.999, warmup_steps=10)
    )
    assert schedule.decay_at(1) == pytest.approx(0.9 + 0.099 * 0.1)
    assert schedule.decay_at(10) == pytest.approx(0.999)


@pytest.mark.parametrize("mode", ["exponential", "rational", "classic", "constant"])
def test_all_modes_are_monotonic_and_bounded(mode):
    cfg = DecayWarmupConfig(
        mode=mode, decay_start=0.05, decay_max=0.999, warmup_steps=12
    )
    schedule = DecayWarmup(cfg)
    values = schedule.values(60)
    assert all(0.0 <= value <= 1.0 for value in values)
    for previous, current in zip(values, values[1:]):
        assert current + 1e-15 >= previous, (mode, previous, current)
    assert values[-1] >= values[0]


def test_exponential_formula():
    schedule = DecayWarmup(
        DecayWarmupConfig(
            mode="exponential", decay_start=0.0, decay_max=1.0, warmup_steps=4
        )
    )
    assert schedule.decay_at(4) == pytest.approx(1.0 - math.exp(-1.0))


def test_schedule_is_stateless_and_checkpointable():
    schedule = DecayWarmup(
        DecayWarmupConfig(mode="linear", decay_max=0.95, warmup_steps=3)
    )
    state = schedule.state_dict()
    restored = DecayWarmup.from_state_dict(state)
    assert restored.config == schedule.config
    for step in range(1, 20):
        assert restored.decay_at(step) == schedule.decay_at(step)


def test_clock_state_roundtrip():
    clock = OptimizerStepClock(initial_step=7, initial_empty_windows=2)
    restored = OptimizerStepClock()
    restored.load_state_dict(clock.state_dict())
    assert restored.step == 7
    assert restored.empty_windows == 2
    assert restored.advance() == 8
