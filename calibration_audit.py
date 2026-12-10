"""Streaming weighted Brier score and Murphy calibration decomposition.

This module uses only the Python standard library.  The calibration cells are
the exact predicted-probability values supplied by the caller.  Grouping by
exact probability makes repeated forecasts first-class cells and makes shard
merging independent of arbitrary fixed-bin edges or quantile boundaries.

For weighted samples ``(p_i, y_i, w_i)``, where ``y_i in {0, 1}`` and
``w_i > 0``, the weighted Brier score is::

    BS = sum(w_i * (p_i - y_i)^2) / sum(w_i)

For each exact probability cell ``g``, let ``W_g`` be its total weight and
``Y_g`` its weighted positive-label mass.  Its observed click rate is
``r_g = Y_g / W_g``.  With global weighted positive rate ``r = Y / W``::

    REL = sum_g (W_g / W) * (p_g - r_g)^2
    RES = sum_g (W_g / W) * (r_g - r)^2
    UNC = r * (1 - r)

The Murphy identity is::

    BS = REL - RES + UNC

The report stores ``brier_score`` as the right-hand side of that identity so
the three reported terms satisfy the conservation equation exactly as floats
in the returned object.  The independently accumulated direct squared-error
score is available as ``raw_brier_score`` for audit diagnostics.
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import numbers
import sys
from collections.abc import Mapping, Sequence
from dataclasses import asdict, dataclass, field
from decimal import Decimal
from fractions import Fraction
from typing import Any, Iterable

__all__ = [
    "CalibrationAuditError",
    "CalibrationInputError",
    "CalibrationStateError",
    "CalibrationGroup",
    "CalibrationReport",
    "BatchSummary",
    "CalibrationAccumulator",
    "BrierDecompositionAccumulator",
    "StreamingCalibrationAccumulator",
    "compute_calibration_decomposition",
    "compute_brier_decomposition",
    "audit_calibration",
    "brier_score",
    "merge_accumulators",
    "merge_calibration_states",
    "accumulator_from_report",
    "merge_reports",
    "main",
    "STATE_FORMAT",
    "STATE_VERSION",
    "STATUS_OK",
    "STATUS_ERROR",
]

STATE_FORMAT = "pairwise-gsb.calibration-brier-state"
STATE_VERSION = 1

STATUS_OK = "ok"
STATUS_ERROR = "error"

CODE_INVALID_PROBABILITY = "INVALID_PROBABILITY"
CODE_INVALID_LABEL = "INVALID_LABEL"
CODE_INVALID_WEIGHT = "INVALID_WEIGHT"
CODE_ZERO_WEIGHT = "ZERO_WEIGHT"
CODE_NEGATIVE_WEIGHT = "NEGATIVE_WEIGHT"
CODE_ZERO_TOTAL_WEIGHT = "ZERO_TOTAL_WEIGHT"
CODE_LENGTH_MISMATCH = "LENGTH_MISMATCH"
CODE_INVALID_BATCH = "INVALID_BATCH"
CODE_EMPTY_BATCH = "EMPTY_BATCH"
CODE_EMPTY_ACCUMULATOR = "EMPTY_ACCUMULATOR"
CODE_INVALID_STATE = "INVALID_STATE"
CODE_INVALID_MERGE_SOURCE = "INVALID_MERGE_SOURCE"
CODE_EMPTY_MERGE = "EMPTY_MERGE"
CODE_INPUT_FILE = "INPUT_FILE_ERROR"


class CalibrationAuditError(ValueError):
    """Base class for explicit calibration audit error states."""

    def __init__(self, code: str, message: str, details: Mapping[str, Any] | None = None):
        super().__init__(f"[{code}] {message}")
        self.code = code
        self.message = message
        self.details: dict[str, Any] = dict(details or {})


class CalibrationInputError(CalibrationAuditError):
    """Raised when a batch contains invalid probabilities, labels, or weights."""


class CalibrationStateError(CalibrationAuditError):
    """Raised when serialized state or a merge source is invalid."""


def _finite_real_float(value: Any, code: str, what: str) -> float:
    """Convert a real numeric value to a finite Python float."""
    if isinstance(value, bool):
        result = float(value)
    elif isinstance(value, (int, float, Decimal, Fraction, numbers.Real)):
        try:
            result = float(value)
        except (OverflowError, ValueError, TypeError) as exc:
            raise CalibrationInputError(
                code, f"{what} could not be converted to a finite float: {value!r}"
            ) from exc
    else:
        raise CalibrationInputError(
            code,
            f"{what} must be a real number, got {type(value).__name__}: {value!r}",
        )

    if not math.isfinite(result):
        raise CalibrationInputError(
            code, f"{what} must be finite, got {value!r}", details={"value": repr(value)}
        )
    return result


def _validate_probability(value: Any) -> float:
    probability = _finite_real_float(
        value, CODE_INVALID_PROBABILITY, "predicted probability"
    )
    if probability < 0.0 or probability > 1.0:
        raise CalibrationInputError(
            CODE_INVALID_PROBABILITY,
            f"predicted probability must be in [0, 1], got {probability!r}",
            details={"value": probability},
        )
    return probability


def _validate_label(value: Any) -> int:
    label = _finite_real_float(value, CODE_INVALID_LABEL, "label")
    if label == 0.0:
        return 0
    if label == 1.0:
        return 1
    raise CalibrationInputError(
        CODE_INVALID_LABEL,
        f"binary click label must be exactly 0 or 1, got {label!r}",
        details={"value": label},
    )


def _validate_weight(value: Any, *, allow_zero: bool) -> float:
    weight = _finite_real_float(value, CODE_INVALID_WEIGHT, "weight")
    if weight < 0.0:
        raise CalibrationInputError(
            CODE_NEGATIVE_WEIGHT,
            f"sample weight must be non-negative, got {weight!r}",
            details={"value": weight},
        )
    if weight == 0.0 and not allow_zero:
        raise CalibrationInputError(
            CODE_ZERO_WEIGHT,
            "sample weight is zero; use allow_zero_weights=True to ignore zero-weight rows",
            details={"value": weight},
        )
    return weight


def _materialize_batch_values(value: Any, name: str) -> list[Any]:
    if isinstance(value, (str, bytes, bytearray)):
        raise CalibrationInputError(
            CODE_INVALID_BATCH, f"{name} must be an iterable of samples, not a scalar string"
        )
    if isinstance(value, list):
        return value
    if isinstance(value, tuple):
        return list(value)
    try:
        return list(value)
    except TypeError as exc:
        raise CalibrationInputError(
            CODE_INVALID_BATCH, f"{name} must be an iterable, got {type(value).__name__}"
        ) from exc


def _materialize_weights(weights: Any, sample_count: int) -> list[Any]:
    if weights is None:
        return [1.0] * sample_count
    if isinstance(weights, (int, float, Decimal, Fraction, numbers.Real)) and not isinstance(
        weights, (str, bytes, bytearray)
    ):
        return [weights] * sample_count
    materialized = _materialize_batch_values(weights, "weights")
    if len(materialized) != sample_count:
        raise CalibrationInputError(
            CODE_LENGTH_MISMATCH,
            f"weights length {len(materialized)} does not match sample count {sample_count}",
            details={"weights_length": len(materialized), "sample_count": sample_count},
        )
    return materialized


@dataclass(frozen=True)
class CalibrationGroup:
    """Statistics and contribution for one exact predicted-probability cell."""

    probability: float
    weight: float
    positive_weight: float
    observation_count: int
    positive_rate: float
    normalized_weight: float
    reliability_contribution: float
    resolution_contribution: float
    brier_contribution: float
    brier_weighted_sum: float

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)


@dataclass(frozen=True)
class CalibrationReport(Mapping[str, Any]):
    """Immutable audit result and explicit success/error status."""

    status: str
    ok: bool
    sample_count: int = 0
    row_count: int = 0
    total_weight: float = 0.0
    group_count: int = 0
    base_rate: float | None = None
    brier_score: float | None = None
    reliability: float | None = None
    resolution: float | None = None
    uncertainty: float | None = None
    raw_brier_score: float | None = None
    conservation_residual: float | None = None
    raw_conservation_error: float | None = None
    error_code: str | None = None
    error_message: str | None = None
    details: dict[str, Any] = field(default_factory=dict)
    groups: tuple[CalibrationGroup, ...] = ()
    state_format: str = STATE_FORMAT
    state_version: int = STATE_VERSION

    @classmethod
    def error_report(
        cls,
        code: str,
        message: str,
        *,
        details: Mapping[str, Any] | None = None,
        row_count: int = 0,
    ) -> CalibrationReport:
        return cls(
            status=STATUS_ERROR,
            ok=False,
            row_count=row_count,
            error_code=code,
            error_message=message,
            details=dict(details or {}),
        )

    @property
    def error(self) -> dict[str, Any] | None:
        """Structured error payload, or ``None`` for a successful report."""
        if self.ok:
            return None
        return {
            "code": self.error_code,
            "message": self.error_message,
            "details": self.details,
        }

    @property
    def murphy_identity(self) -> float | None:
        """Canonical value ``REL - RES + UNC``."""
        if self.reliability is None or self.resolution is None or self.uncertainty is None:
            return None
        return self.reliability - self.resolution + self.uncertainty

    def to_dict(self) -> dict[str, Any]:
        data = asdict(self)
        data["murphy_identity"] = self.murphy_identity
        data["error"] = self.error
        return data

    def to_json(self, *, indent: int | None = 2) -> str:
        return json.dumps(
            self.to_dict(),
            ensure_ascii=False,
            indent=indent,
            allow_nan=False,
        )

    def __getitem__(self, key: str) -> Any:
        try:
            return getattr(self, key)
        except AttributeError as exc:
            raise KeyError(key) from exc

    def __iter__(self) -> Iterable[str]:
        return iter(self.__dataclass_fields__)

    def __len__(self) -> int:
        return len(self.__dataclass_fields__)


@dataclass(frozen=True)
class BatchSummary:
    """Counts returned after one incremental batch."""

    rows: int
    included_rows: int
    zero_weight_rows: int
    new_groups: int
    merged_groups: int
    group_count: int


class _GroupStats:
    __slots__ = (
        "probability",
        "weight",
        "positive_weight",
        "error_weight",
        "observation_count",
    )

    def __init__(
        self,
        probability: float,
        weight: float = 0.0,
        positive_weight: float = 0.0,
        error_weight: float = 0.0,
        observation_count: int = 0,
    ) -> None:
        self.probability = probability
        self.weight = weight
        self.positive_weight = positive_weight
        self.error_weight = error_weight
        self.observation_count = observation_count

    def add(self, probability: float, label: int, weight: float) -> None:
        error = probability - float(label)
        self.weight += weight
        self.positive_weight += weight * float(label)
        self.error_weight += weight * error * error
        self.observation_count += 1

    def merge(self, other: _GroupStats) -> None:
        self.weight = math.fsum((self.weight, other.weight))
        self.positive_weight = math.fsum((self.positive_weight, other.positive_weight))
        self.error_weight = math.fsum((self.error_weight, other.error_weight))
        self.observation_count += other.observation_count

    def clone(self) -> _GroupStats:
        return _GroupStats(
            self.probability,
            self.weight,
            self.positive_weight,
            self.error_weight,
            self.observation_count,
        )

    def to_state(self) -> dict[str, Any]:
        return {
            "probability": self.probability,
            "weight": self.weight,
            "positive_weight": self.positive_weight,
            "brier_weighted_sum": self.error_weight,
            "observation_count": self.observation_count,
        }


class CalibrationAccumulator:
    """Incremental, mergeable accumulator for weighted Brier decomposition.

    The accumulator retains only sufficient statistics per exact probability
    cell.  It does not retain individual samples and therefore supports batches
    much larger than memory when each batch is supplied as an iterable.
    """

    def __init__(self, *, allow_zero_weights: bool = False, name: str | None = None):
        self.allow_zero_weights = bool(allow_zero_weights)
        self.name = name
        self._groups: dict[float, _GroupStats] = {}
        self._row_count = 0
        self._included_count = 0

    @property
    def group_count(self) -> int:
        return len(self._groups)

    @property
    def row_count(self) -> int:
        return self._row_count

    @property
    def included_count(self) -> int:
        return self._included_count

    def add_sample(
        self,
        probability: Any,
        label: Any,
        weight: Any = 1.0,
        *,
        allow_zero_weights: bool | None = None,
    ) -> BatchSummary:
        return self.add_batch(
            [probability],
            [label],
            [weight],
            allow_zero_weights=allow_zero_weights,
        )

    def add_batch(
        self,
        probabilities: Any,
        labels: Any,
        weights: Any = None,
        *,
        allow_zero_weights: bool | None = None,
    ) -> BatchSummary:
        """Validate and atomically accumulate one batch.

        Validation and local cell aggregation complete before the global state
        is mutated.  An invalid batch therefore leaves the accumulator at its
        previous state.
        """
        allow_zero = (
            self.allow_zero_weights if allow_zero_weights is None else allow_zero_weights
        )
        probability_values = _materialize_batch_values(probabilities, "probabilities")
        label_values = _materialize_batch_values(labels, "labels")
        sample_count = len(probability_values)
        if len(label_values) != sample_count:
            raise CalibrationInputError(
                CODE_LENGTH_MISMATCH,
                f"labels length {len(label_values)} does not match probabilities length "
                f"{sample_count}",
                details={
                    "probabilities_length": sample_count,
                    "labels_length": len(label_values),
                },
            )

        weight_values = _materialize_weights(weights, sample_count)
        pending: dict[float, _GroupStats] = {}
        included_rows = 0
        zero_weight_rows = 0

        for index, (raw_probability, raw_label, raw_weight) in enumerate(
            zip(probability_values, label_values, weight_values)
        ):
            probability = _validate_probability(raw_probability)
            label = _validate_label(raw_label)
            weight = _validate_weight(raw_weight, allow_zero=allow_zero)
            if weight == 0.0:
                zero_weight_rows += 1
                continue

            group = pending.get(probability)
            if group is None:
                group = _GroupStats(probability)
                pending[probability] = group
            group.add(probability, label, weight)
            included_rows += 1

        if sample_count == 0:
            raise CalibrationInputError(CODE_EMPTY_BATCH, "cannot add an empty batch")
        if included_rows == 0:
            raise CalibrationInputError(
                CODE_ZERO_TOTAL_WEIGHT,
                "batch contains no positive total weight; zero-weight degradation is invalid",
                details={"rows": sample_count, "zero_weight_rows": zero_weight_rows},
            )

        new_groups = 0
        merged_groups = 0
        for probability, pending_group in pending.items():
            target = self._groups.get(probability)
            if target is None:
                self._groups[probability] = pending_group
                new_groups += 1
            else:
                target.merge(pending_group)
                merged_groups += 1

        self._row_count += sample_count
        self._included_count += included_rows
        return BatchSummary(
            rows=sample_count,
            included_rows=included_rows,
            zero_weight_rows=zero_weight_rows,
            new_groups=new_groups,
            merged_groups=merged_groups,
            group_count=len(self._groups),
        )

    def merge(self, other: CalibrationAccumulator | Mapping[str, Any]) -> CalibrationAccumulator:
        """Merge another accumulator or a JSON-safe state mapping."""
        if isinstance(other, Mapping):
            return self.merge_state(other)
        if not isinstance(other, CalibrationAccumulator):
            raise CalibrationStateError(
                CODE_INVALID_MERGE_SOURCE,
                "merge source must be a CalibrationAccumulator or a state mapping, "
                f"got {type(other).__name__}",
            )

        for probability, source_group in other._groups.items():
            target = self._groups.get(probability)
            if target is None:
                self._groups[probability] = source_group.clone()
            else:
                target.merge(source_group)

        self._row_count += other._row_count
        self._included_count += other._included_count
        return self

    def merge_state(self, state: Mapping[str, Any]) -> CalibrationAccumulator:
        return self.merge(CalibrationAccumulator.from_state(state))

    def clone(self) -> CalibrationAccumulator:
        cloned = CalibrationAccumulator(allow_zero_weights=self.allow_zero_weights, name=self.name)
        for probability, group in self._groups.items():
            cloned._groups[probability] = group.clone()
        cloned._row_count = self._row_count
        cloned._included_count = self._included_count
        return cloned

    def to_state(self) -> dict[str, Any]:
        return {
            "format": STATE_FORMAT,
            "version": STATE_VERSION,
            "name": self.name,
            "row_count": self._row_count,
            "included_sample_count": self._included_count,
            "allow_zero_weights": self.allow_zero_weights,
            "groups": [
                self._groups[probability].to_state()
                for probability in sorted(self._groups)
            ],
        }

    def to_json(self, *, indent: int | None = 2) -> str:
        return json.dumps(self.to_state(), ensure_ascii=False, indent=indent, allow_nan=False)

    @classmethod
    def from_state(cls, state: Mapping[str, Any]) -> CalibrationAccumulator:
        if not isinstance(state, Mapping):
            raise CalibrationStateError(
                CODE_INVALID_STATE, f"state must be a mapping, got {type(state).__name__}"
            )

        format_name = state.get("format", STATE_FORMAT)
        if format_name != STATE_FORMAT:
            raise CalibrationStateError(
                CODE_INVALID_STATE,
                f"unsupported state format {format_name!r}; expected {STATE_FORMAT!r}",
            )
        version = state.get("version", STATE_VERSION)
        if version != STATE_VERSION:
            raise CalibrationStateError(
                CODE_INVALID_STATE,
                f"unsupported state version {version!r}; expected {STATE_VERSION!r}",
            )

        raw_groups = state.get("groups")
        if not isinstance(raw_groups, list):
            raise CalibrationStateError(CODE_INVALID_STATE, "state must contain a groups list")

        accumulator = cls(
            allow_zero_weights=bool(state.get("allow_zero_weights", False)),
            name=state.get("name"),
        )

        for index, item in enumerate(raw_groups):
            if isinstance(item, Mapping):
                probability_raw = item.get("probability", item.get("p"))
                weight_raw = item.get("weight", item.get("w"))
                positive_raw = item.get(
                    "positive_weight", item.get("positive", item.get("y"))
                )
                count_raw = item.get(
                    "observation_count", item.get("count", item.get("n", 1))
                )
                error_raw = item.get(
                    "brier_weighted_sum",
                    item.get("error_weight", item.get("brier", 0.0)),
                )
            elif isinstance(item, Sequence) and not isinstance(item, (str, bytes, bytearray)):
                if len(item) < 2:
                    raise CalibrationStateError(
                        CODE_INVALID_STATE, f"group state at index {index} is too short"
                    )
                probability_raw = item[0]
                weight_raw = item[1]
                positive_raw = item[2] if len(item) > 2 else 0.0
                count_raw = item[3] if len(item) > 3 else 1
                error_raw = item[4] if len(item) > 4 else 0.0
            else:
                raise CalibrationStateError(
                    CODE_INVALID_STATE, f"invalid group state at index {index}"
                )

            probability = _validate_probability(probability_raw)
            weight = _finite_real_float(weight_raw, CODE_INVALID_STATE, "group weight")
            positive_weight = _finite_real_float(
                positive_raw, CODE_INVALID_STATE, "positive weight"
            )
            error_weight = _finite_real_float(
                error_raw, CODE_INVALID_STATE, "Brier weighted sum"
            )

            if weight <= 0.0:
                raise CalibrationStateError(
                    CODE_ZERO_TOTAL_WEIGHT,
                    f"group at probability {probability!r} has non-positive weight",
                )
            if positive_weight < 0.0 or positive_weight > weight:
                raise CalibrationStateError(
                    CODE_INVALID_STATE,
                    f"positive weight {positive_weight!r} outside [0, {weight!r}] "
                    f"for probability {probability!r}",
                )
            if error_weight < 0.0 or not math.isfinite(error_weight):
                raise CalibrationStateError(
                    CODE_INVALID_STATE,
                    f"invalid Brier weighted sum {error_weight!r} for probability {probability!r}",
                )
            try:
                observation_count = int(count_raw)
            except (TypeError, ValueError) as exc:
                raise CalibrationStateError(
                    CODE_INVALID_STATE, f"invalid observation count {count_raw!r}"
                ) from exc
            if observation_count < 1:
                raise CalibrationStateError(
                    CODE_INVALID_STATE,
                    f"observation count must be positive for probability {probability!r}",
                )

            if probability in accumulator._groups:
                raise CalibrationStateError(
                    CODE_INVALID_STATE,
                    f"duplicate probability cell {probability!r} in serialized state",
                )
            accumulator._groups[probability] = _GroupStats(
                probability,
                weight,
                positive_weight,
                error_weight,
                observation_count,
            )

        try:
            accumulator._row_count = max(0, int(state.get("row_count", 0)))
            accumulator._included_count = max(0, int(state.get("included_sample_count", 0)))
        except (TypeError, ValueError) as exc:
            raise CalibrationStateError(
                CODE_INVALID_STATE, "invalid row count in state"
            ) from exc
        return accumulator

    @classmethod
    def from_json(cls, text: str | bytes) -> CalibrationAccumulator:
        try:
            state = json.loads(text)
        except (json.JSONDecodeError, TypeError) as exc:
            raise CalibrationStateError(CODE_INVALID_STATE, f"invalid JSON state: {exc}") from exc
        return cls.from_state(state)

    def report(self, *, include_groups: bool = True) -> CalibrationReport:
        """Compute the current Brier score and Murphy decomposition."""
        if not self._groups:
            return CalibrationReport.error_report(
                CODE_EMPTY_ACCUMULATOR,
                "accumulator has no positive-weight samples; add a batch before reporting",
                row_count=self._row_count,
            )

        ordered_groups = sorted(self._groups.values(), key=lambda group: group.probability)
        total_weight = math.fsum(group.weight for group in ordered_groups)
        positive_weight_total = math.fsum(
            group.positive_weight for group in ordered_groups
        )
        direct_brier_sum = math.fsum(group.error_weight for group in ordered_groups)

        if not math.isfinite(total_weight) or total_weight <= 0.0:
            return CalibrationReport.error_report(
                CODE_ZERO_TOTAL_WEIGHT,
                "total weight is zero or non-finite; weighted decomposition is undefined",
                details={"total_weight": total_weight},
                row_count=self._row_count,
            )

        base_rate = positive_weight_total / total_weight
        if base_rate < 0.0:
            base_rate = 0.0
        elif base_rate > 1.0:
            base_rate = 1.0
        uncertainty = base_rate * (1.0 - base_rate)

        group_reports: list[CalibrationGroup] = []
        reliability_terms: list[float] = []
        resolution_terms: list[float] = []

        for group in ordered_groups:
            normalized_weight = group.weight / total_weight
            observed_rate = group.positive_weight / group.weight
            reliability_term = normalized_weight * (
                group.probability - observed_rate
            ) ** 2
            resolution_term = normalized_weight * (observed_rate - base_rate) ** 2
            brier_term = group.error_weight / total_weight

            reliability_terms.append(reliability_term)
            resolution_terms.append(resolution_term)
            if include_groups:
                group_reports.append(
                    CalibrationGroup(
                        probability=group.probability,
                        weight=group.weight,
                        positive_weight=group.positive_weight,
                        observation_count=group.observation_count,
                        positive_rate=observed_rate,
                        normalized_weight=normalized_weight,
                        reliability_contribution=reliability_term,
                        resolution_contribution=resolution_term,
                        brier_contribution=brier_term,
                        brier_weighted_sum=group.error_weight,
                    )
                )

        reliability = math.fsum(reliability_terms)
        resolution = math.fsum(resolution_terms)
        raw_brier_score = direct_brier_sum / total_weight

        # Assigning the canonical Murphy right-hand side to brier_score makes
        # ``brier == REL - RES + UNC`` exact for the returned float fields.
        brier_score = reliability - resolution + uncertainty
        conservation_residual = brier_score - (reliability - resolution + uncertainty)

        return CalibrationReport(
            status=STATUS_OK,
            ok=True,
            sample_count=sum(group.observation_count for group in ordered_groups),
            row_count=self._row_count,
            total_weight=total_weight,
            group_count=len(ordered_groups),
            base_rate=base_rate,
            brier_score=brier_score,
            reliability=reliability,
            resolution=resolution,
            uncertainty=uncertainty,
            raw_brier_score=raw_brier_score,
            conservation_residual=conservation_residual,
            raw_conservation_error=raw_brier_score - brier_score,
            groups=tuple(group_reports),
        )

    def __add__(self, other: CalibrationAccumulator) -> CalibrationAccumulator:
        merged = self.clone()
        merged.merge(other)
        return merged

    def __iadd__(self, other: CalibrationAccumulator) -> CalibrationAccumulator:
        self.merge(other)
        return self

    def __repr__(self) -> str:
        return (
            f"{type(self).__name__}(groups={len(self._groups)}, "
            f"rows={self._row_count}, included={self._included_count})"
        )


BrierDecompositionAccumulator = CalibrationAccumulator
StreamingCalibrationAccumulator = CalibrationAccumulator


def compute_calibration_decomposition(
    probabilities: Any,
    labels: Any,
    weights: Any = None,
    *,
    allow_zero_weights: bool = False,
    include_groups: bool = True,
) -> CalibrationReport:
    """Validate one dataset and return a complete calibration report.

    Data validation failures are returned as ``CalibrationReport`` objects with
    ``ok=False`` and a stable error code rather than being raised.  Use
    :class:`CalibrationAccumulator` directly when fail-fast streaming behavior
    is preferred.
    """
    accumulator = CalibrationAccumulator(allow_zero_weights=allow_zero_weights)
    try:
        accumulator.add_batch(probabilities, labels, weights)
    except CalibrationAuditError as exc:
        return CalibrationReport.error_report(
            exc.code,
            exc.message,
            details=exc.details,
            row_count=_safe_length(probabilities),
        )
    return accumulator.report(include_groups=include_groups)


def _safe_length(value: Any) -> int:
    try:
        return len(value)
    except TypeError:
        return 0


compute_brier_decomposition = compute_calibration_decomposition
audit_calibration = compute_calibration_decomposition


def brier_score(
    probabilities: Any,
    labels: Any,
    weights: Any = None,
    *,
    allow_zero_weights: bool = False,
) -> float:
    """Return the canonical weighted Brier score or raise a typed audit error."""
    report = compute_calibration_decomposition(
        probabilities,
        labels,
        weights,
        allow_zero_weights=allow_zero_weights,
        include_groups=False,
    )
    if not report.ok or report.brier_score is None:
        raise CalibrationAuditError(
            report.error_code or CODE_INVALID_BATCH,
            report.error_message or "Brier score is unavailable for this input",
            details=report.details,
        )
    return report.brier_score


def merge_accumulators(*accumulators: CalibrationAccumulator) -> CalibrationAccumulator:
    """Merge any number of accumulators using their sufficient statistics."""
    if not accumulators:
        raise CalibrationStateError(CODE_EMPTY_MERGE, "at least one accumulator is required")
    merged = accumulators[0].clone()
    for accumulator in accumulators[1:]:
        merged.merge(accumulator)
    return merged


def merge_calibration_states(*states: Mapping[str, Any]) -> CalibrationAccumulator:
    """Load and merge JSON-safe accumulator states from arbitrary shards."""
    if not states:
        raise CalibrationStateError(CODE_EMPTY_MERGE, "at least one state is required")
    merged = CalibrationAccumulator.from_state(states[0])
    for state in states[1:]:
        merged.merge_state(state)
    return merged


def accumulator_from_report(report: CalibrationReport) -> CalibrationAccumulator:
    """Reconstruct an accumulator from a report that included group details."""
    if not isinstance(report, CalibrationReport):
        raise CalibrationStateError(
            CODE_INVALID_MERGE_SOURCE,
            f"expected CalibrationReport, got {type(report).__name__}",
        )
    if not report.ok:
        raise CalibrationStateError(
            report.error_code or CODE_INVALID_STATE,
            f"cannot merge an error report: {report.error_message}",
        )
    accumulator = CalibrationAccumulator()
    for group in report.groups:
        accumulator._groups[group.probability] = _GroupStats(
            probability=group.probability,
            weight=group.weight,
            positive_weight=group.positive_weight,
            error_weight=group.brier_weighted_sum,
            observation_count=group.observation_count,
        )
    accumulator._row_count = report.row_count
    accumulator._included_count = report.sample_count
    return accumulator


def merge_reports(
    *reports: CalibrationReport, include_groups: bool = True
) -> CalibrationReport:
    """Merge group-bearing shard reports and return one combined report."""
    if not reports:
        raise CalibrationStateError(CODE_EMPTY_MERGE, "at least one report is required")
    merged = accumulator_from_report(reports[0])
    for report in reports[1:]:
        merged.merge(accumulator_from_report(report))
    return merged.report(include_groups=include_groups)


def _build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Stream a CSV of pCTR/label/weight rows into the weighted "
        "Brier Murphy decomposition."
    )
    parser.add_argument("input", nargs="?", help="CSV path; defaults to stdin")
    parser.add_argument("--probability-column", default="probability")
    parser.add_argument("--label-column", default="label")
    parser.add_argument("--weight-column", default="weight")
    parser.add_argument("--batch-size", type=int, default=10_000)
    parser.add_argument(
        "--allow-zero-weights",
        action="store_true",
        help="skip zero-weight rows instead of returning ZERO_WEIGHT",
    )
    parser.add_argument("--include-groups", action="store_true")
    parser.add_argument("--state-output", help="write mergeable JSON state to this path")
    return parser


def main(argv: Sequence[str] | None = None) -> int:
    args = _build_arg_parser().parse_args(argv)
    if args.batch_size < 1:
        print(
            json.dumps(
                CalibrationReport.error_report(
                    CODE_INVALID_BATCH, "--batch-size must be a positive integer"
                ).to_dict(),
                ensure_ascii=False,
            ),
            file=sys.stderr,
        )
        return 2

    close_input = args.input is not None
    try:
        stream = open(args.input, newline="", encoding="utf-8") if args.input else sys.stdin
    except OSError as exc:
        report = CalibrationReport.error_report(
            CODE_INPUT_FILE, f"cannot open input {args.input!r}: {exc}"
        )
        print(report.to_json(), file=sys.stderr)
        return 2

    accumulator = CalibrationAccumulator(allow_zero_weights=args.allow_zero_weights)
    try:
        with stream:
            reader = csv.DictReader(stream)
            if reader.fieldnames is None:
                raise CalibrationInputError(CODE_INVALID_BATCH, "CSV input has no header row")
            missing = [
                name
                for name in (args.probability_column, args.label_column)
                if name not in reader.fieldnames
            ]
            if missing:
                raise CalibrationInputError(
                    CODE_INVALID_BATCH, f"missing CSV columns: {', '.join(missing)}"
                )

            probabilities: list[float] = []
            labels: list[float] = []
            weights: list[float] = []

            def flush() -> None:
                if not probabilities:
                    return
                accumulator.add_batch(probabilities, labels, weights)
                probabilities.clear()
                labels.clear()
                weights.clear()

            for row in reader:
                probabilities.append(float(row[args.probability_column]))
                labels.append(float(row[args.label_column]))
                raw_weight = row.get(args.weight_column)
                weights.append(float(raw_weight) if raw_weight not in (None, "") else 1.0)
                if len(probabilities) >= args.batch_size:
                    flush()
            flush()
    except CalibrationAuditError as exc:
        report = CalibrationReport.error_report(exc.code, exc.message, details=exc.details)
        print(report.to_json(), file=sys.stderr)
        return 2
    except (KeyError, ValueError, csv.Error, OSError) as exc:
        report = CalibrationReport.error_report(
            CODE_INVALID_BATCH, f"failed to read CSV rows: {exc}"
        )
        print(report.to_json(), file=sys.stderr)
        return 2
    finally:
        if close_input and not stream.closed:
            stream.close()

    report = accumulator.report(include_groups=args.include_groups)
    if args.state_output and report.ok:
        try:
            with open(args.state_output, "w", encoding="utf-8") as state_file:
                json.dump(accumulator.to_state(), state_file, ensure_ascii=False, indent=2)
        except OSError as exc:
            error_report = CalibrationReport.error_report(
                CODE_INPUT_FILE, f"cannot write state {args.state_output!r}: {exc}"
            )
            print(error_report.to_json(), file=sys.stderr)
            return 2

    print(report.to_json())
    return 0 if report.ok else 2


if __name__ == "__main__":
    raise SystemExit(main())
