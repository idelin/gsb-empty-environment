"""Deterministic grouped fake quantization and aligned calibration.

The package exposes:

* :func:`calibrate_grouped` / :class:`GroupedMinMaxObserver` for symmetric and
  affine grouped statistics;
* :func:`grouped_fake_quantize` for fake-quantized forward values with STE
  gradients;
* :class:`CalibrationCoordinator` / :func:`merge_states` for order-independent
  multi-replica synchronization.
"""

from .calibration import (
    CalibrationCoordinator,
    align_observer_states,
    align_qparams_from_observers,
    calibrate_from_shards,
)
from .core import (
    apply_qparams,
    calibrate,
    calibrate_asymmetric,
    calibrate_grouped,
    calibrate_symmetric,
    compute_qparams_from_stats,
    fake_quantize,
    fake_quantize_asymmetric,
    fake_quantize_grouped,
    fake_quantize_per_group,
    fake_quantize_symmetric,
    fake_quantize_with_qparams,
    grouped_fake_quant,
    grouped_fake_quantize,
    normalize_group_size,
    quantize_grouped,
    resolve_quant_range,
    resolve_symmetry,
)
from .observers import (
    FakeQuant,
    FakeQuantize,
    FakeQuantizer,
    GroupedFakeQuant,
    GroupedFakeQuantize,
    GroupedFakeQuantizer,
    GroupedQuantizer,
    GroupedMinMaxObserver,
    GroupedObserver,
    GroupedObserverState,
    MinMaxObserver,
    align_observers,
    merge_observers,
    merge_states,
    synchronize_observer,
    synchronize_observers,
    synchronize_state,
)
from .rounding import stable_round
from .types import (
    FakeQuantResult,
    FrozenGroupedQParams,
    GroupedQParams,
    GroupedQuantResult,
)

__all__ = [
    "CalibrationCoordinator",
    "FakeQuantResult",
    "FakeQuant",
    "FakeQuantize",
    "FakeQuantizer",
    "FrozenGroupedQParams",
    "GroupedFakeQuant",
    "GroupedFakeQuantize",
    "GroupedFakeQuantizer",
    "GroupedQuantizer",
    "GroupedMinMaxObserver",
    "GroupedObserver",
    "GroupedObserverState",
    "GroupedQParams",
    "GroupedQuantResult",
    "MinMaxObserver",
    "align_observer_states",
    "align_observers",
    "align_qparams_from_observers",
    "apply_qparams",
    "calibrate",
    "calibrate_asymmetric",
    "calibrate_from_shards",
    "calibrate_grouped",
    "calibrate_symmetric",
    "compute_qparams_from_stats",
    "fake_quantize",
    "fake_quantize_asymmetric",
    "fake_quantize_grouped",
    "fake_quantize_per_group",
    "fake_quantize_symmetric",
    "fake_quantize_with_qparams",
    "grouped_fake_quant",
    "grouped_fake_quantize",
    "merge_observers",
    "merge_states",
    "normalize_group_size",
    "quantize_grouped",
    "resolve_quant_range",
    "resolve_symmetry",
    "stable_round",
    "synchronize_observer",
    "synchronize_observers",
    "synchronize_state",
]

__version__ = "0.1.0"
