"""Pure-Python sequential monitoring for online experiments.

The module has no third-party dependencies.  Its central guarantees are:

* every update is one pre-specified look at a growing cumulative sample;
* reported ``p_value`` is a running minimum of union-bound calibrated look
  statistics, hence monotone non-increasing and always in ``[0, 1]``;
* the union-bound weights telescope, so continuous peeking is controlled;
* moments are kept as exact ``fractions.Fraction`` sufficient statistics, making
  permutation/order and tree-merge results exact at the state level;
* confidence intervals are affine covariant: translation moves the center by
  the same amount and positive scaling multiplies the half-width by the scale.

The default look budget uses ``look_allocation_mass=0.5`` rather than the full
telescoping mass.  This is a conservative safety margin for finite simulation
and floating-point evaluation.  Set it to ``1.0`` to use the complete budget.
"""

from __future__ import annotations

import math
from dataclasses import asdict, dataclass, field
from decimal import Decimal
from fractions import Fraction
from functools import lru_cache
from numbers import Real
from typing import Any, Iterable, Mapping

__version__ = "1.0.0"

__all__ = [
    "ConfidenceInterval",
    "MonitorSnapshot",
    "ComparisonSnapshot",
    "MultiArmSnapshot",
    "MultiArmComparisonSnapshot",
    "MonitorResult",
    "ComparisonResult",
    "MultiArmResult",
    "MultiArmComparisonResult",
    "MomentSummary",
    "SequentialMonitor",
    "TwoArmSequentialMonitor",
    "MultiArmSequentialMonitor",
    "MultiArmComparisonMonitor",
    "bonferroni_adjust",
    "holm_adjust",
    "merge_monitors",
    "merge_states",
    "merge_comparison_monitors",
    "normalize_confidence_level",
    "regularized_incomplete_beta",
    "student_t_two_sided_critical",
    "student_t_two_sided_p",
    "to_fraction",
]


_FPMIN = 1e-300
_BETA_EPS = 1e-14


def to_fraction(value: Any) -> Fraction:
    """Convert a numeric observation to an exact rational value."""
    if isinstance(value, Fraction):
        return value
    if isinstance(value, bool):
        return Fraction(int(value))
    if isinstance(value, int):
        return Fraction(value)
    if isinstance(value, float):
        if not math.isfinite(value):
            raise ValueError("sample values must be finite")
        return Fraction(value)
    if isinstance(value, Decimal):
        if not value.is_finite():
            raise ValueError("sample values must be finite")
        return Fraction(value)
    if isinstance(value, Real):
        return Fraction(float(value))
    try:
        return Fraction(value)
    except (TypeError, ValueError):
        return Fraction(float(value))


def fraction_float(value: Fraction) -> float:
    """Convert an exact rational to float without raising on huge values."""
    try:
        return float(value)
    except OverflowError:
        return math.copysign(math.inf, value.numerator)


def normalize_confidence_level(
    confidence_level: Any, *, strict: bool = False
) -> tuple[float, bool]:
    """Normalize a confidence level.

    Valid levels are strictly inside ``(0, 1)``.  In non-strict monitoring
    mode an invalid level is mapped to the nearest deterministic boundary:
    non-positive/NaN to ``0.0`` and at-least-one/infinite to ``1.0``.
    """
    try:
        level = float(confidence_level)
    except (TypeError, ValueError) as exc:
        if strict:
            raise TypeError("confidence_level must be a real number") from exc
        return 0.0, False

    if math.isnan(level):
        if strict:
            raise ValueError("confidence_level must not be NaN")
        return 0.0, False
    if math.isinf(level):
        if strict:
            raise ValueError("confidence_level must be finite")
        return (1.0 if level > 0.0 else 0.0), False
    if level <= 0.0:
        if strict:
            raise ValueError("confidence_level must be greater than 0")
        return 0.0, False
    if level >= 1.0:
        if strict:
            raise ValueError("confidence_level must be less than 1")
        return 1.0, False
    return level, True


def _beta_continued_fraction(a: float, b: float, x: float) -> float:
    qab = a + b
    qap = a + 1.0
    qam = a - 1.0

    c = 1.0
    d = 1.0 - qab * x / qap
    if abs(d) < _FPMIN:
        d = _FPMIN
    d = 1.0 / d
    result = d

    for iteration in range(1, 301):
        m2 = 2 * iteration
        aa = iteration * (b - iteration) * x / ((qam + m2) * (a + m2))
        d = 1.0 + aa * d
        if abs(d) < _FPMIN:
            d = _FPMIN
        c = 1.0 + aa / c
        if abs(c) < _FPMIN:
            c = _FPMIN
        d = 1.0 / d
        result *= d * c

        aa = -(a + iteration) * (qab + iteration) * x
        aa /= (a + m2) * (qap + m2)
        d = 1.0 + aa * d
        if abs(d) < _FPMIN:
            d = _FPMIN
        c = 1.0 + aa / c
        if abs(c) < _FPMIN:
            c = _FPMIN
        d = 1.0 / d
        delta = d * c
        result *= delta
        if abs(delta - 1.0) <= _BETA_EPS:
            break
    return result


def regularized_incomplete_beta(a: float, b: float, x: float) -> float:
    """Regularized incomplete beta ``I_x(a, b)`` using only ``math``."""
    if x <= 0.0:
        return 0.0
    if x >= 1.0:
        return 1.0

    log_beta = math.lgamma(a) + math.lgamma(b) - math.lgamma(a + b)
    log_beta_density = (
        a * math.log(x) + b * math.log1p(-x) - log_beta
    )
    beta_density = math.exp(log_beta_density)

    if x < (a + 1.0) / (a + b + 2.0):
        value = beta_density * _beta_continued_fraction(a, b, x) / a
    else:
        value = 1.0 - (
            beta_density * _beta_continued_fraction(b, a, 1.0 - x) / b
        )
    return min(1.0, max(0.0, value))


def student_t_two_sided_p(t_statistic: float, degrees_of_freedom: float) -> float:
    """Two-sided Student-t p-value.

    For ``df <= 0`` the defensive deterministic result is ``1``.  Infinite
    evidence maps to ``0``.
    """
    if degrees_of_freedom <= 0:
        return 1.0
    if not math.isfinite(t_statistic):
        return 0.0
    if t_statistic == 0.0:
        return 1.0

    df = float(degrees_of_freedom)
    if not math.isfinite(df):
        df = 100_000.0
    x = df / (df + t_statistic * t_statistic)
    return regularized_incomplete_beta(df / 2.0, 0.5, x)


@lru_cache(maxsize=4096)
def _student_t_critical_cached(
    confidence: float, degrees_of_freedom: float
) -> float:
    target_alpha = 1.0 - confidence
    low = 0.0
    high = 1.0

    while student_t_two_sided_p(high, degrees_of_freedom) > target_alpha:
        low = high
        high *= 2.0
        if not math.isfinite(high) or high > 1e100:
            return math.inf

    for _ in range(80):
        middle = (low + high) * 0.5
        if student_t_two_sided_p(middle, degrees_of_freedom) > target_alpha:
            low = middle
        else:
            high = middle
    return (low + high) * 0.5


def student_t_two_sided_critical(
    confidence_level: Any, degrees_of_freedom: float
) -> float:
    """Return the two-sided central Student-t critical value."""
    confidence, valid = normalize_confidence_level(confidence_level)
    if confidence <= 0.0:
        return 0.0
    if confidence >= 1.0:
        return math.inf
    df = float(degrees_of_freedom)
    if df <= 0:
        return math.inf
    if not math.isfinite(df):
        df = 100_000.0
    return _student_t_critical_cached(confidence, df)


def bonferroni_adjust(p_values: Iterable[float]) -> list[float]:
    """Apply ``min(1, K * p)`` family-wise correction."""
    values = [float(p) for p in p_values]
    count = len(values)
    if count == 0:
        return []
    return [min(1.0, max(0.0, count * p)) for p in values]


def holm_adjust(p_values: Iterable[float]) -> list[float]:
    """Apply the step-up Holm adjustment to a snapshot of p-values."""
    values = [min(1.0, max(0.0, float(p))) for p in p_values]
    count = len(values)
    adjusted = [1.0] * count
    if count == 0:
        return adjusted
    order = sorted(range(count), key=lambda index: values[index])
    running = 0.0
    for rank, index in enumerate(order):
        running = max(running, (count - rank) * values[index])
        adjusted[index] = min(1.0, running)
    return adjusted


@dataclass(frozen=True)
class ConfidenceInterval:
    lower: float
    upper: float
    center: float
    half_width: float
    confidence_level: float
    valid_confidence: bool = True
    degenerate: bool = False

    def as_dict(self) -> dict[str, float | bool]:
        return asdict(self)

    def contains(self, value: float) -> bool:
        return self.lower <= value <= self.upper


@dataclass(frozen=True)
class MonitorSnapshot:
    name: str | None
    count: int
    mean: float
    variance: float | None
    standard_error: float | None
    p_value: float
    raw_p_value: float
    look_count: int
    alpha: float
    significant: bool
    confidence_interval: ConfidenceInterval
    ready: bool = True

    def as_dict(self) -> dict[str, Any]:
        return asdict(self)


@dataclass(frozen=True)
class ComparisonSnapshot:
    name: str | None
    treatment_count: int
    control_count: int
    treatment_mean: float
    control_mean: float
    difference: float
    null_difference: float
    degrees_of_freedom: float | None
    p_value: float
    raw_p_value: float
    look_count: int
    alpha: float
    significant: bool
    confidence_interval: ConfidenceInterval
    ready: bool = True

    def as_dict(self) -> dict[str, Any]:
        return asdict(self)


@dataclass(frozen=True)
class MultiArmSnapshot:
    arm_names: tuple[str, ...]
    alpha: float
    correction: str
    global_p_value: float
    significant: bool
    raw_p_values: dict[str, float]
    adjusted_p_values: dict[str, float]
    arm_results: dict[str, MonitorSnapshot]
    simultaneous_intervals: dict[str, ConfidenceInterval]

    def as_dict(self) -> dict[str, Any]:
        return asdict(self)


@dataclass(frozen=True)
class MultiArmComparisonSnapshot:
    treatment_names: tuple[str, ...]
    control_name: str
    alpha: float
    correction: str
    global_p_value: float
    significant: bool
    raw_p_values: dict[str, float]
    adjusted_p_values: dict[str, float]
    comparison_results: dict[str, ComparisonSnapshot]
    simultaneous_intervals: dict[str, ConfidenceInterval]

    def as_dict(self) -> dict[str, Any]:
        return asdict(self)


@dataclass
class MomentSummary:
    """Order-independent exact sufficient statistics for one sample stream."""

    count: int = 0
    total: Fraction = field(default_factory=Fraction)
    sum_squares: Fraction = field(default_factory=Fraction)

    def add(self, value: Any) -> "MomentSummary":
        rational = to_fraction(value)
        self.count += 1
        self.total += rational
        self.sum_squares += rational * rational
        return self

    def add_many(self, values: Any) -> "MomentSummary":
        if isinstance(values, (str, bytes, bytearray)):
            raise TypeError("a batch must be an iterable of numeric samples")
        if isinstance(values, (Real, Fraction, Decimal)) or isinstance(
            values, (int, float)
        ):
            values = [values]
        for value in values:
            self.add(value)
        return self

    def merge(self, other: "MomentSummary") -> "MomentSummary":
        if not isinstance(other, MomentSummary):
            raise TypeError("can only merge MomentSummary instances")
        self.count += other.count
        self.total += other.total
        self.sum_squares += other.sum_squares
        return self

    def merged(self, other: "MomentSummary") -> "MomentSummary":
        result = MomentSummary(self.count, self.total, self.sum_squares)
        return result.merge(other)

    @property
    def mean(self) -> Fraction:
        if self.count == 0:
            return Fraction(0)
        return self.total / self.count

    def centered_cross_product(self) -> Fraction:
        """Return ``n * sum(x^2) - (sum x)^2 = n * sum((x-mean)^2)``."""
        return self.count * self.sum_squares - self.total * self.total

    def sample_variance(self) -> Fraction | None:
        if self.count < 2:
            return None
        cross = self.centered_cross_product()
        if cross == 0:
            return Fraction(0)
        return cross / (self.count * (self.count - 1))


def _register_look(
    look_count: int, best_score: float, raw_p: float, allocation_mass: float
) -> tuple[int, float]:
    next_count = look_count + 1
    weight = allocation_mass / (next_count * (next_count + 1))
    score = raw_p / weight
    return next_count, min(best_score, score)


def _monotone_p_value(look_count: int, best_score: float) -> float:
    if look_count == 0 or math.isinf(best_score):
        return 1.0
    return min(1.0, max(0.0, best_score))


def _interval_from_standard_error(
    center: float,
    standard_error_squared: Fraction,
    degrees_of_freedom: float,
    confidence_level: Any,
    *,
    degenerate: bool = False,
) -> ConfidenceInterval:
    confidence, valid = normalize_confidence_level(confidence_level)
    if degenerate or standard_error_squared == 0:
        width = 0.0
        return ConfidenceInterval(
            center - width,
            center + width,
            center,
            width,
            confidence,
            valid,
            True,
        )

    if confidence <= 0.0:
        width = 0.0
    elif confidence >= 1.0:
        width = math.inf
    else:
        critical = student_t_two_sided_critical(confidence, degrees_of_freedom)
        standard_error = math.sqrt(fraction_float(standard_error_squared))
        width = critical * standard_error

    return ConfidenceInterval(
        center - width,
        center + width,
        center,
        width,
        confidence,
        valid,
        False,
    )


class SequentialMonitor:
    """Streaming monitor for one numeric metric against a fixed null value."""

    def __init__(
        self,
        confidence_level: Any = 0.95,
        *,
        null_value: Any = 0.0,
        alpha: float = 0.05,
        name: str | None = None,
        look_allocation_mass: float = 0.5,
        strict_confidence: bool = False,
    ) -> None:
        self.requested_confidence_level = confidence_level
        self.confidence_level, self.confidence_valid = normalize_confidence_level(
            confidence_level, strict=strict_confidence
        )
        self.strict_confidence = strict_confidence
        if not math.isfinite(float(alpha)) or not 0.0 < float(alpha) < 1.0:
            raise ValueError("alpha must be strictly between 0 and 1")
        mass = float(look_allocation_mass)
        if not math.isfinite(mass) or not 0.0 < mass <= 1.0:
            raise ValueError("look_allocation_mass must be in (0, 1]")

        self.alpha = float(alpha)
        self.look_allocation_mass = mass
        self.null_value = to_fraction(null_value)
        self.name = name
        self.moments = MomentSummary()
        self.look_count = 0
        self.best_score = math.inf
        self.last_snapshot: MonitorSnapshot | None = None

    @property
    def p_value(self) -> float:
        return _monotone_p_value(self.look_count, self.best_score)

    pvalue = p_value

    @property
    def significant(self) -> bool:
        return self.p_value <= self.alpha

    @property
    def ci(self) -> ConfidenceInterval:
        return self.confidence_interval()

    interval = ci

    def add_batch(self, values: Iterable[Any]) -> MonitorSnapshot:
        """Add one batch and record one sequential look."""
        self.moments.add_many(values)
        raw_p = self.current_raw_p()
        self.look_count, self.best_score = _register_look(
            self.look_count,
            self.best_score,
            raw_p,
            self.look_allocation_mass,
        )
        snapshot = self.snapshot()
        self.last_snapshot = snapshot
        return snapshot

    # Concise alias used by streaming callers.
    update = add_batch
    record_batch = add_batch
    update_batch = add_batch
    add = add_batch

    def current_raw_p(self) -> float:
        """Fixed-look Student-t p-value from the current cumulative moments."""
        count = self.moments.count
        if count < 2:
            return 1.0

        cross = self.moments.centered_cross_product()
        deviation = self.moments.total - count * self.null_value
        if cross == 0:
            return 0.0 if deviation != 0 else 1.0

        t_squared = deviation * deviation * (count - 1) / cross
        t_statistic = math.sqrt(max(0.0, fraction_float(t_squared)))
        return student_t_two_sided_p(t_statistic, count - 1)

    def confidence_interval(
        self, confidence_level: Any = None
    ) -> ConfidenceInterval:
        level = (
            self.requested_confidence_level
            if confidence_level is None
            else confidence_level
        )
        count = self.moments.count
        center = fraction_float(self.moments.mean)
        if count == 0:
            return _interval_from_standard_error(
                center, Fraction(0), 1, level, degenerate=True
            )

        cross = self.moments.centered_cross_product()
        if count == 1 or cross == 0:
            return _interval_from_standard_error(
                center, Fraction(0), count - 1, level, degenerate=True
            )

        standard_error_squared = cross / (count * count * (count - 1))
        return _interval_from_standard_error(
            center, standard_error_squared, count - 1, level
        )

    def sequential_interval(self, alpha: float | None = None) -> ConfidenceInterval:
        """Union-bound interval for the current look at the chosen family alpha."""
        target_alpha = self.alpha if alpha is None else float(alpha)
        if self.look_count == 0:
            return self.confidence_interval()
        weight = self.look_allocation_mass / (
            self.look_count * (self.look_count + 1)
        )
        allocated_alpha = min(1.0, max(0.0, target_alpha * weight))
        return self.confidence_interval(1.0 - allocated_alpha)

    def snapshot(self, alpha: float | None = None) -> MonitorSnapshot:
        effective_alpha = self.alpha if alpha is None else float(alpha)
        interval = self.confidence_interval()
        variance_fraction = self.moments.sample_variance()
        variance = None if variance_fraction is None else fraction_float(
            variance_fraction
        )
        standard_error = (
            None
            if variance is None
            else math.sqrt(variance / self.moments.count)
        )
        return MonitorSnapshot(
            name=self.name,
            count=self.moments.count,
            mean=interval.center,
            variance=variance,
            standard_error=standard_error,
            p_value=self.p_value,
            raw_p_value=self.current_raw_p(),
            look_count=self.look_count,
            alpha=effective_alpha,
            significant=self.p_value <= effective_alpha,
            confidence_interval=interval,
            ready=self.moments.count > 0,
        )

    def result(self, alpha: float | None = None) -> MonitorSnapshot:
        return self.snapshot(alpha)

    def clone(self) -> "SequentialMonitor":
        cloned = SequentialMonitor(
            self.requested_confidence_level,
            null_value=self.null_value,
            alpha=self.alpha,
            name=self.name,
            look_allocation_mass=self.look_allocation_mass,
            strict_confidence=self.strict_confidence,
        )
        cloned.confidence_level = self.confidence_level
        cloned.confidence_valid = self.confidence_valid
        cloned.moments = MomentSummary(
            self.moments.count, self.moments.total, self.moments.sum_squares
        )
        cloned.look_count = self.look_count
        cloned.best_score = self.best_score
        return cloned

    def merge(self, other: "SequentialMonitor") -> "SequentialMonitor":
        """Merge two independent shard monitors.

        Moment addition and the monotone evidence minimum are associative and
        commutative, so tree shape and shard merge order do not affect the
        resulting state.
        """
        if not isinstance(other, SequentialMonitor):
            raise TypeError("can only merge SequentialMonitor instances")
        if self.null_value != other.null_value:
            raise ValueError("cannot merge monitors with different null values")
        if self.look_allocation_mass != other.look_allocation_mass:
            raise ValueError("cannot merge monitors with different look budgets")

        merged = self.clone()
        merged.moments.merge(other.moments)
        merged.look_count += other.look_count
        merged.best_score = min(self.best_score, other.best_score)
        merged.name = self.name if self.name == other.name else None
        merged.last_snapshot = None
        return merged

    @classmethod
    def merge_many(
        cls, monitors: Iterable["SequentialMonitor"]
    ) -> "SequentialMonitor":
        monitor_list = list(monitors)
        if not monitor_list:
            raise ValueError("at least one monitor is required")
        merged = monitor_list[0].clone()
        for monitor in monitor_list[1:]:
            merged = merged.merge(monitor)
        return merged

    def to_state_dict(self) -> dict[str, Any]:
        return {
            "type": "SequentialMonitor",
            "version": 1,
            "name": self.name,
            "confidence_level": self.requested_confidence_level,
            "confidence_valid": self.confidence_valid,
            "alpha": self.alpha,
            "null_value": str(self.null_value),
            "look_allocation_mass": self.look_allocation_mass,
            "look_count": self.look_count,
            "best_score": None if math.isinf(self.best_score) else self.best_score,
            "moments": {
                "count": self.moments.count,
                "total": str(self.moments.total),
                "sum_squares": str(self.moments.sum_squares),
            },
        }

    @classmethod
    def from_state_dict(cls, state: Mapping[str, Any]) -> "SequentialMonitor":
        moments_state = state["moments"]
        monitor = cls(
            state.get("confidence_level", 0.95),
            null_value=Fraction(str(state.get("null_value", "0"))),
            alpha=float(state.get("alpha", 0.05)),
            name=state.get("name"),
            look_allocation_mass=float(
                state.get("look_allocation_mass", 0.5)
            ),
        )
        monitor.confidence_valid = bool(state.get("confidence_valid", True))
        monitor.moments = MomentSummary(
            int(moments_state["count"]),
            Fraction(str(moments_state["total"])),
            Fraction(str(moments_state["sum_squares"])),
        )
        monitor.look_count = int(state.get("look_count", 0))
        best_score = state.get("best_score")
        monitor.best_score = math.inf if best_score is None else float(best_score)
        return monitor


def merge_monitors(
    monitors: Iterable[SequentialMonitor],
) -> SequentialMonitor:
    """Functional wrapper around :meth:`SequentialMonitor.merge_many`."""
    return SequentialMonitor.merge_many(monitors)


merge_states = merge_monitors


class TwoArmSequentialMonitor:
    """Streaming Welch comparison of two independent sample streams."""

    def __init__(
        self,
        confidence_level: Any = 0.95,
        *,
        null_difference: Any = 0.0,
        alpha: float = 0.05,
        name: str | None = None,
        look_allocation_mass: float = 0.5,
        strict_confidence: bool = False,
    ) -> None:
        self.requested_confidence_level = confidence_level
        self.confidence_level, self.confidence_valid = normalize_confidence_level(
            confidence_level, strict=strict_confidence
        )
        self.strict_confidence = strict_confidence
        if not math.isfinite(float(alpha)) or not 0.0 < float(alpha) < 1.0:
            raise ValueError("alpha must be strictly between 0 and 1")
        mass = float(look_allocation_mass)
        if not math.isfinite(mass) or not 0.0 < mass <= 1.0:
            raise ValueError("look_allocation_mass must be in (0, 1]")

        self.alpha = float(alpha)
        self.look_allocation_mass = mass
        self.null_difference = to_fraction(null_difference)
        self.name = name
        self.treatment = MomentSummary()
        self.control = MomentSummary()
        self.look_count = 0
        self.best_score = math.inf
        self.last_snapshot: ComparisonSnapshot | None = None

    @property
    def p_value(self) -> float:
        return _monotone_p_value(self.look_count, self.best_score)

    pvalue = p_value

    @property
    def significant(self) -> bool:
        return self.p_value <= self.alpha

    @property
    def ci(self) -> ConfidenceInterval:
        return self.confidence_interval()

    interval = ci

    def add_batch(
        self, treatment_values: Iterable[Any], control_values: Iterable[Any]
    ) -> ComparisonSnapshot:
        self.treatment.add_many(treatment_values)
        self.control.add_many(control_values)
        raw_p, _, _, _ = self._components()
        self.look_count, self.best_score = _register_look(
            self.look_count,
            self.best_score,
            raw_p,
            self.look_allocation_mass,
        )
        snapshot = self.snapshot()
        self.last_snapshot = snapshot
        return snapshot

    update = add_batch
    update_batch = add_batch

    def _components(
        self,
    ) -> tuple[float, float, float, float | None]:
        n1 = self.treatment.count
        n2 = self.control.count
        if n1 < 2 or n2 < 2:
            return 1.0, 0.0, 0.0, None

        cross1 = self.treatment.centered_cross_product()
        cross2 = self.control.centered_cross_product()
        variance_term1 = cross1 / (n1 * n1 * (n1 - 1))
        variance_term2 = cross2 / (n2 * n2 * (n2 - 1))
        standard_error_squared = variance_term1 + variance_term2
        difference = self.treatment.mean - self.control.mean
        delta = difference - self.null_difference

        if standard_error_squared == 0:
            raw_p = 0.0 if delta != 0 else 1.0
            return raw_p, fraction_float(difference), 0.0, None

        t_squared = delta * delta / standard_error_squared
        t_statistic = math.sqrt(max(0.0, fraction_float(t_squared)))
        denominator = (
            variance_term1 * variance_term1 / (n1 - 1)
            + variance_term2 * variance_term2 / (n2 - 1)
        )
        degrees_freedom = (
            standard_error_squared * standard_error_squared / denominator
        )
        df_float = min(
            100_000.0, max(1.0, fraction_float(degrees_freedom))
        )
        raw_p = student_t_two_sided_p(t_statistic, df_float)
        return (
            raw_p,
            fraction_float(difference),
            fraction_float(standard_error_squared),
            df_float,
        )

    def confidence_interval(
        self, confidence_level: Any = None
    ) -> ConfidenceInterval:
        level = (
            self.requested_confidence_level
            if confidence_level is None
            else confidence_level
        )
        _, center, se_squared_float, df = self._components()
        if df is None:
            return _interval_from_standard_error(
                center, Fraction(0), 1, level, degenerate=True
            )
        se_squared_fraction = self.treatment.centered_cross_product() / (
            self.treatment.count * self.treatment.count * (self.treatment.count - 1)
        ) + self.control.centered_cross_product() / (
            self.control.count * self.control.count * (self.control.count - 1)
        )
        return _interval_from_standard_error(
            center, se_squared_fraction, df, level
        )

    def sequential_interval(self, alpha: float | None = None) -> ConfidenceInterval:
        target_alpha = self.alpha if alpha is None else float(alpha)
        if self.look_count == 0:
            return self.confidence_interval()
        weight = self.look_allocation_mass / (
            self.look_count * (self.look_count + 1)
        )
        allocated_alpha = min(1.0, max(0.0, target_alpha * weight))
        return self.confidence_interval(1.0 - allocated_alpha)

    def snapshot(self, alpha: float | None = None) -> ComparisonSnapshot:
        effective_alpha = self.alpha if alpha is None else float(alpha)
        raw_p, center, _, df = self._components()
        interval = self.confidence_interval()
        return ComparisonSnapshot(
            name=self.name,
            treatment_count=self.treatment.count,
            control_count=self.control.count,
            treatment_mean=fraction_float(self.treatment.mean),
            control_mean=fraction_float(self.control.mean),
            difference=center,
            null_difference=fraction_float(self.null_difference),
            degrees_of_freedom=df,
            p_value=self.p_value,
            raw_p_value=raw_p,
            look_count=self.look_count,
            alpha=effective_alpha,
            significant=self.p_value <= effective_alpha,
            confidence_interval=interval,
            ready=self.treatment.count > 0 and self.control.count > 0,
        )

    def result(self, alpha: float | None = None) -> ComparisonSnapshot:
        return self.snapshot(alpha)

    def clone(self) -> "TwoArmSequentialMonitor":
        cloned = TwoArmSequentialMonitor(
            self.requested_confidence_level,
            null_difference=self.null_difference,
            alpha=self.alpha,
            name=self.name,
            look_allocation_mass=self.look_allocation_mass,
            strict_confidence=self.strict_confidence,
        )
        cloned.confidence_level = self.confidence_level
        cloned.confidence_valid = self.confidence_valid
        cloned.treatment = MomentSummary(
            self.treatment.count,
            self.treatment.total,
            self.treatment.sum_squares,
        )
        cloned.control = MomentSummary(
            self.control.count, self.control.total, self.control.sum_squares
        )
        cloned.look_count = self.look_count
        cloned.best_score = self.best_score
        return cloned

    def merge(self, other: "TwoArmSequentialMonitor") -> "TwoArmSequentialMonitor":
        if not isinstance(other, TwoArmSequentialMonitor):
            raise TypeError("can only merge TwoArmSequentialMonitor instances")
        if self.null_difference != other.null_difference:
            raise ValueError("cannot merge comparisons with different nulls")
        if self.look_allocation_mass != other.look_allocation_mass:
            raise ValueError("cannot merge comparisons with different budgets")
        merged = self.clone()
        merged.treatment.merge(other.treatment)
        merged.control.merge(other.control)
        merged.look_count += other.look_count
        merged.best_score = min(self.best_score, other.best_score)
        merged.name = self.name if self.name == other.name else None
        merged.last_snapshot = None
        return merged

    @classmethod
    def merge_many(
        cls, monitors: Iterable["TwoArmSequentialMonitor"]
    ) -> "TwoArmSequentialMonitor":
        monitor_list = list(monitors)
        if not monitor_list:
            raise ValueError("at least one comparison is required")
        merged = monitor_list[0].clone()
        for monitor in monitor_list[1:]:
            merged = merged.merge(monitor)
        return merged


    def to_state_dict(self) -> dict[str, Any]:
        return {
            "type": "TwoArmSequentialMonitor",
            "version": 1,
            "name": self.name,
            "confidence_level": self.requested_confidence_level,
            "confidence_valid": self.confidence_valid,
            "alpha": self.alpha,
            "null_difference": str(self.null_difference),
            "look_allocation_mass": self.look_allocation_mass,
            "look_count": self.look_count,
            "best_score": None
            if math.isinf(self.best_score)
            else self.best_score,
            "treatment": {
                "count": self.treatment.count,
                "total": str(self.treatment.total),
                "sum_squares": str(self.treatment.sum_squares),
            },
            "control": {
                "count": self.control.count,
                "total": str(self.control.total),
                "sum_squares": str(self.control.sum_squares),
            },
        }

    @classmethod
    def from_state_dict(cls, state: Mapping[str, Any]) -> "TwoArmSequentialMonitor":
        treatment_state = state["treatment"]
        control_state = state["control"]
        monitor = cls(
            state.get("confidence_level", 0.95),
            null_difference=Fraction(str(state.get("null_difference", "0"))),
            alpha=float(state.get("alpha", 0.05)),
            name=state.get("name"),
            look_allocation_mass=float(
                state.get("look_allocation_mass", 0.5)
            ),
        )
        monitor.confidence_valid = bool(state.get("confidence_valid", True))
        monitor.treatment = MomentSummary(
            int(treatment_state["count"]),
            Fraction(str(treatment_state["total"])),
            Fraction(str(treatment_state["sum_squares"])),
        )
        monitor.control = MomentSummary(
            int(control_state["count"]),
            Fraction(str(control_state["total"])),
            Fraction(str(control_state["sum_squares"])),
        )
        monitor.look_count = int(state.get("look_count", 0))
        best_score = state.get("best_score")
        monitor.best_score = math.inf if best_score is None else float(best_score)
        return monitor


def merge_comparison_monitors(
    monitors: Iterable[TwoArmSequentialMonitor],
) -> TwoArmSequentialMonitor:
    return TwoArmSequentialMonitor.merge_many(monitors)


class MultiArmSequentialMonitor:
    """Simultaneous monitoring of named independent metric arms."""

    def __init__(
        self,
        arm_names: Iterable[str],
        confidence_level: Any = 0.95,
        *,
        alpha: float = 0.05,
        correction: str = "bonferroni",
        null_value: Any = 0.0,
        look_allocation_mass: float = 0.5,
        strict_confidence: bool = False,
    ) -> None:
        names = tuple(arm_names)
        if not names:
            raise ValueError("at least one arm name is required")
        if len(set(names)) != len(names):
            raise ValueError("arm names must be unique")
        if correction not in {"bonferroni", "holm", "none"}:
            raise ValueError("correction must be 'bonferroni', 'holm', or 'none'")
        if not math.isfinite(float(alpha)) or not 0.0 < float(alpha) < 1.0:
            raise ValueError("alpha must be strictly between 0 and 1")

        self.arm_names = names
        self.confidence_level = confidence_level
        self.alpha = float(alpha)
        self.correction = correction
        self.null_value = null_value
        self.look_allocation_mass = look_allocation_mass
        self.strict_confidence = strict_confidence
        self.arms: dict[str, SequentialMonitor] = {
            name: SequentialMonitor(
                confidence_level,
                null_value=null_value,
                alpha=self.alpha,
                name=name,
                look_allocation_mass=look_allocation_mass,
                strict_confidence=strict_confidence,
            )
            for name in names
        }

    def update(
        self,
        batches: Any = None,
        batch: Iterable[Any] | None = None,
        **kwargs: Any,
    ) -> MultiArmSnapshot:
        if isinstance(batches, Mapping):
            batch_mapping = batches
        elif isinstance(batches, str):
            arm_name = batches
            arm_batch = batch if batch is not None else kwargs.get("values")
            if arm_batch is None:
                raise TypeError("single-arm update requires a batch argument")
            self.update_arm(arm_name, arm_batch)
            return self.snapshot()
        else:
            raise TypeError(
                "update expects a mapping of arm names to batches or "
                "(arm_name, batch)"
            )
        for name, batch in batches.items():
            if name not in self.arms:
                raise KeyError(f"unknown arm: {name!r}")
            self.arms[name].add_batch(batch)
        return self.snapshot()

    def update_arm(self, name: str, batch: Iterable[Any]) -> MultiArmSnapshot:
        if name not in self.arms:
            raise KeyError(f"unknown arm: {name!r}")
        self.arms[name].add_batch(batch)
        return self.snapshot()

    def _adjusted(self, raw: dict[str, float]) -> dict[str, float]:
        values = [raw[name] for name in self.arm_names]
        if self.correction == "bonferroni":
            adjusted_values = bonferroni_adjust(values)
        elif self.correction == "holm":
            adjusted_values = holm_adjust(values)
        else:
            adjusted_values = list(values)
        return dict(zip(self.arm_names, adjusted_values))

    def snapshot(self) -> MultiArmSnapshot:
        arm_results = {
            name: monitor.snapshot(alpha=self.alpha / len(self.arm_names))
            for name, monitor in self.arms.items()
        }
        raw = {name: monitor.p_value for name, monitor in self.arms.items()}
        adjusted = self._adjusted(raw)
        global_p = min(adjusted.values()) if adjusted else 1.0
        simultaneous_confidence = (
            1.0 - self.alpha / len(self.arm_names)
            if self.correction == "bonferroni"
            else self.confidence_level
        )
        simultaneous_intervals = {
            name: monitor.confidence_interval(simultaneous_confidence)
            for name, monitor in self.arms.items()
        }
        return MultiArmSnapshot(
            arm_names=self.arm_names,
            alpha=self.alpha,
            correction=self.correction,
            global_p_value=global_p,
            significant=global_p <= self.alpha,
            raw_p_values=raw,
            adjusted_p_values=adjusted,
            arm_results=arm_results,
            simultaneous_intervals=simultaneous_intervals,
        )

    def merge(self, other: "MultiArmSequentialMonitor") -> "MultiArmSequentialMonitor":
        if self.arm_names != other.arm_names:
            raise ValueError("cannot merge multi-arm monitors with different arms")
        if self.correction != other.correction or self.alpha != other.alpha:
            raise ValueError("cannot merge multi-arm monitors with different correction")
        merged = MultiArmSequentialMonitor(
            self.arm_names,
            confidence_level=self.confidence_level,
            alpha=self.alpha,
            correction=self.correction,
            null_value=self.null_value,
            look_allocation_mass=self.look_allocation_mass,
            strict_confidence=self.strict_confidence,
        )
        for name in self.arm_names:
            merged.arms[name] = self.arms[name].merge(other.arms[name])
        return merged

    def to_state_dict(self) -> dict[str, Any]:
        return {
            "type": "MultiArmSequentialMonitor",
            "version": 1,
            "arm_names": list(self.arm_names),
            "alpha": self.alpha,
            "correction": self.correction,
            "null_value": str(to_fraction(self.null_value)),
            "look_allocation_mass": self.look_allocation_mass,
            "arms": {
                name: monitor.to_state_dict() for name, monitor in self.arms.items()
            },
        }


class MultiArmComparisonMonitor:
    """Simultaneous treatment-versus-control Welch comparisons."""

    def __init__(
        self,
        treatment_names: Iterable[str],
        control_name: str = "control",
        confidence_level: Any = 0.95,
        *,
        alpha: float = 0.05,
        correction: str = "bonferroni",
        null_difference: Any = 0.0,
        look_allocation_mass: float = 0.5,
        strict_confidence: bool = False,
    ) -> None:
        treatments = tuple(treatment_names)
        if not treatments:
            raise ValueError("at least one treatment arm is required")
        names = treatments + (control_name,)
        if len(set(names)) != len(names):
            raise ValueError("treatment and control names must be unique")
        if correction not in {"bonferroni", "holm", "none"}:
            raise ValueError("correction must be 'bonferroni', 'holm', or 'none'")

        self.treatment_names = treatments
        self.control_name = control_name
        self.confidence_level = confidence_level
        self.alpha = float(alpha)
        self.correction = correction
        self.null_difference = null_difference
        self.look_allocation_mass = look_allocation_mass
        self.strict_confidence = strict_confidence
        self.comparisons: dict[str, TwoArmSequentialMonitor] = {
            name: TwoArmSequentialMonitor(
                confidence_level,
                null_difference=null_difference,
                alpha=self.alpha,
                name=f"{name}_vs_{control_name}",
                look_allocation_mass=look_allocation_mass,
                strict_confidence=strict_confidence,
            )
            for name in treatments
        }

    def update(
        self, batches: Mapping[str, Iterable[Any]]
    ) -> MultiArmComparisonSnapshot:
        if self.control_name not in batches:
            raise KeyError(f"missing control batch: {self.control_name!r}")
        control_batch = list(batches[self.control_name])
        for treatment in self.treatment_names:
            if treatment not in batches:
                raise KeyError(f"missing treatment batch: {treatment!r}")
            self.comparisons[treatment].add_batch(
                batches[treatment], control_batch
            )
        return self.snapshot()

    def snapshot(self) -> MultiArmComparisonSnapshot:
        results = {
            name: comparison.snapshot(alpha=self.alpha / len(self.treatment_names))
            for name, comparison in self.comparisons.items()
        }
        raw = {name: comparison.p_value for name, comparison in self.comparisons.items()}
        values = [raw[name] for name in self.treatment_names]
        if self.correction == "bonferroni":
            adjusted_values = bonferroni_adjust(values)
        elif self.correction == "holm":
            adjusted_values = holm_adjust(values)
        else:
            adjusted_values = list(values)
        adjusted = dict(zip(self.treatment_names, adjusted_values))
        global_p = min(adjusted.values())
        simultaneous_confidence = (
            1.0 - self.alpha / len(self.treatment_names)
            if self.correction == "bonferroni"
            else self.confidence_level
        )
        intervals = {
            name: comparison.confidence_interval(simultaneous_confidence)
            for name, comparison in self.comparisons.items()
        }
        return MultiArmComparisonSnapshot(
            treatment_names=self.treatment_names,
            control_name=self.control_name,
            alpha=self.alpha,
            correction=self.correction,
            global_p_value=global_p,
            significant=global_p <= self.alpha,
            raw_p_values=raw,
            adjusted_p_values=adjusted,
            comparison_results=results,
            simultaneous_intervals=intervals,
        )

    def merge(
        self, other: "MultiArmComparisonMonitor"
    ) -> "MultiArmComparisonMonitor":
        if self.treatment_names != other.treatment_names:
            raise ValueError("cannot merge comparison monitors with different arms")
        if self.control_name != other.control_name:
            raise ValueError("cannot merge comparison monitors with different control")
        merged = MultiArmComparisonMonitor(
            self.treatment_names,
            self.control_name,
            confidence_level=self.confidence_level,
            alpha=self.alpha,
            correction=self.correction,
            null_difference=self.null_difference,
            look_allocation_mass=self.look_allocation_mass,
            strict_confidence=self.strict_confidence,
        )
        for name in self.treatment_names:
            merged.comparisons[name] = self.comparisons[name].merge(
                other.comparisons[name]
            )
        return merged

    def to_state_dict(self) -> dict[str, Any]:
        return {
            "type": "MultiArmComparisonMonitor",
            "version": 1,
            "treatment_names": list(self.treatment_names),
            "control_name": self.control_name,
            "alpha": self.alpha,
            "correction": self.correction,
            "null_difference": str(to_fraction(self.null_difference)),
            "look_allocation_mass": self.look_allocation_mass,
            "comparisons": {
                name: comparison.to_state_dict()
                if hasattr(comparison, "to_state_dict")
                else {}
                for name, comparison in self.comparisons.items()
            },
        }


MonitorResult = MonitorSnapshot
ComparisonResult = ComparisonSnapshot
MultiArmResult = MultiArmSnapshot
MultiArmComparisonResult = MultiArmComparisonSnapshot
SequentialStatsMonitor = SequentialMonitor
OnlineSequentialMonitor = SequentialMonitor
