"""Pure-standard-library competing-risk CIF and multi-group Gray tests.

The module is intentionally dependency free.  It supports right-censoring,
delayed entry (left truncation), tied event times, arbitrary hashable group
and cause labels, and up to sixteen competing failure causes.

Typical streaming use::

    model = CompetingRiskAnalyzer()
    model.add(group="A", time=12.0, cause=1, entry=0.0)
    model.add(group="A", time=18.0, cause=0)          # censored
    result = model.fit()

    result.overall[1].times
    result.overall[1].cif
    result.overall[1].variance
    result.tests[1]

Column-oriented use is faster for large arrays::

    result = analyze_arrays(times, causes, groups, entries)
"""

from __future__ import annotations

import math
import time
from array import array
from bisect import bisect_right
from dataclasses import dataclass, field
from typing import Any, Iterable, Mapping, Sequence

__version__ = "1.0.0"

__all__ = [
    "CompetingRiskError",
    "ValidationError",
    "StepTable",
    "CompetingRiskModel",
    "CompetingRiskEstimator",
    "CompetingRisks",
    "CompetingRiskCIF",
    "CIFAnalyzer",
    "GrayTest",
    "CauseStepTable",
    "GrayTestResult",
    "CIFEvaluation",
    "AnalysisResult",
    "CompetingRiskAnalyzer",
    "CompetingRiskStream",
    "analyze",
    "analyze_records",
    "analyze_arrays",
    "compute_competing_risks",
    "calculate_cumulative_incidence",
    "cumulative_incidence",
    "cuminc",
    "gray_test",
    "gray_k_sample_test",
    "chi2_sf",
]


class CompetingRiskError(ValueError):
    """Raised for invalid input or an unidentified competing-risk result."""


ValidationError = CompetingRiskError


_CENSOR_LABELS = frozenset(
    {
        0,
        None,
        "0",
        "",
        "censor",
        "censored",
        "censoring",
        "CENSOR",
        "CENSORED",
        "CENSORING",
        "censored_at",
    }
)

_FP_MASK = (1 << 64) - 1
_FP_PRIME = 1_000_003


def _finite_float(value: Any, field_name: str) -> float:
    if isinstance(value, bool):
        raise CompetingRiskError(
            f"{field_name} must be a finite real number; got boolean {value!r}"
        )
    if isinstance(value, int):
        result = float(value)
    elif isinstance(value, float):
        result = value
    else:
        try:
            result = float(value)
        except (TypeError, ValueError, OverflowError) as exc:
            raise CompetingRiskError(
                f"{field_name} must be a finite real number; got {value!r}"
            ) from exc
    if not math.isfinite(result):
        raise CompetingRiskError(
            f"{field_name} must be finite; got {value!r} ({result!r})"
        )
    return result


def _label_sort_key(label: Any) -> tuple[Any, ...]:
    if isinstance(label, bool):
        return (0, float(label), "")
    if isinstance(label, (int, float)):
        try:
            return (0, float(label), "")
        except OverflowError:
            return (2, type(label).__name__, repr(label))
    if isinstance(label, str):
        return (1, label, "")
    return (2, type(label).__name__, repr(label))


def _is_censored(cause: Any, censor_code: Any, event: bool | None) -> bool:
    if event is False:
        return True
    if event is True:
        return False
    if censor_code is not None and cause == censor_code:
        return True
    return cause in _CENSOR_LABELS


def chi2_sf(x: float, df: int) -> float:
    """Survival function of a chi-square distribution with integer ``df``."""

    x = _finite_float(x, "statistic")
    if not isinstance(df, int) or isinstance(df, bool) or df <= 0:
        raise CompetingRiskError("chi-square degrees of freedom must be a positive integer")
    if x <= 0.0:
        return 1.0

    z = 0.5 * x
    if df % 2 == 0:
        half_df = df // 2
        term = 1.0
        total = 1.0
        for index in range(1, half_df):
            term *= z / index
            total += term
        return min(1.0, max(0.0, math.exp(-z) * total))

    increments = (df - 1) // 2
    result = math.erfc(math.sqrt(z))
    term = 2.0 * math.sqrt(z) * math.exp(-z) / math.sqrt(math.pi)
    denominator = 1.5
    for _ in range(increments):
        result += term
        term *= z / denominator
        denominator += 1.0
    return min(1.0, max(0.0, result))


def _solve_linear(matrix: list[list[float]], rhs: list[float]) -> list[float]:
    size = len(rhs)
    if size == 0:
        return []
    work = [row[:] for row in matrix]
    values = list(rhs)

    for column in range(size):
        pivot_row = max(range(column, size), key=lambda row: abs(work[row][column]))
        pivot = work[pivot_row][column]
        scale = max(1.0, max(abs(item) for row in work for item in row))
        if abs(pivot) <= 1e-14 * scale:
            for row in range(size):
                work[row][row] += 1e-12 * scale
            pivot = work[column][column]
        if pivot_row != column:
            work[column], work[pivot_row] = work[pivot_row], work[column]
            values[column], values[pivot_row] = values[pivot_row], values[column]
            pivot = work[column][column]

        for row in range(column + 1, size):
            factor = work[row][column] / pivot
            if factor == 0.0:
                continue
            work[row][column] = 0.0
            for column_index in range(column + 1, size):
                work[row][column_index] -= factor * work[column][column_index]
            values[row] -= factor * values[column]

    solution = [0.0] * size
    for row in range(size - 1, -1, -1):
        remainder = values[row]
        for column in range(row + 1, size):
            remainder -= work[row][column] * solution[column]
        denominator = work[row][row]
        if abs(denominator) <= 1e-300:
            solution[row] = 0.0
        else:
            solution[row] = remainder / denominator
    return solution


@dataclass
class CauseStepTable:
    """Step values and pointwise variance for one cause."""

    cause: Any
    times: array[float] = field(default_factory=lambda: array("d"))
    cif: array[float] = field(default_factory=lambda: array("d"))
    variance: array[float] = field(default_factory=lambda: array("d"))
    counts: array[int] = field(default_factory=lambda: array("q"))

    def __len__(self) -> int:
        return len(self.times)

    @property
    def standard_error(self) -> array[float]:
        return array("d", (math.sqrt(max(0.0, float(value))) for value in self.variance))

    def value_at(self, time: Any) -> tuple[float, float]:
        when = _finite_float(time, "time")
        index = bisect_right(self.times, when) - 1
        if index < 0:
            return 0.0, 0.0
        return float(self.cif[index]), float(self.variance[index])

    def to_dict(self) -> dict[str, Any]:
        return {
            "cause": self.cause,
            "times": self.times.tolist(),
            "cif": self.cif.tolist(),
            "variance": self.variance.tolist(),
            "standard_error": self.standard_error.tolist(),
            "counts": self.counts.tolist(),
        }

    def __getitem__(self, key: str) -> Any:
        if key == "times":
            return self.times
        if key == "cif" or key == "est" or key == "estimate":
            return self.cif
        if key == "variance" or key == "var":
            return self.variance
        if key in ("standard_error", "se", "stderr"):
            return self.standard_error
        if key == "counts":
            return self.counts
        raise KeyError(key)


StepTable = CauseStepTable


@dataclass
class GrayTestResult:
    """Gray K-sample subdistribution test for one cause."""

    cause: Any
    statistic: float
    df: int
    p_value: float
    group_order: list[Any]
    scores: list[float]
    covariance: list[list[float]]
    method: str = "gray-aalen-johansen-score"

    def to_dict(self) -> dict[str, Any]:
        return {
            "cause": self.cause,
            "statistic": self.statistic,
            "df": self.df,
            "p_value": self.p_value,
            "group_order": self.group_order,
            "scores": self.scores,
            "covariance": self.covariance,
            "method": self.method,
        }

    def __getitem__(self, key: str) -> Any:
        if key in ("statistic", "stat", "chi2", "chisq"):
            return self.statistic
        if key in ("p_value", "pvalue", "p"):
            return self.p_value
        if key == "df" or key == "degrees_of_freedom":
            return self.df
        raise KeyError(key)


@dataclass
class CIFEvaluation:
    time: float
    cif: dict[Any, float]
    variance: dict[Any, float]
    total_failure_probability: float
    survival: float
    conservation_error: float

    def to_dict(self) -> dict[str, Any]:
        return {
            "time": self.time,
            "cif": dict(self.cif),
            "variance": dict(self.variance),
            "total_failure_probability": self.total_failure_probability,
            "survival": self.survival,
            "conservation_error": self.conservation_error,
        }


@dataclass
class AnalysisResult:
    causes: list[Any]
    groups: list[Any]
    overall: dict[Any, CauseStepTable]
    by_group: dict[Any, dict[Any, CauseStepTable]]
    tests: dict[Any, GrayTestResult]
    survival_times: array[float]
    survival: array[float]
    conservation_error: float
    elapsed_seconds: float
    max_causes: int

    @property
    def tables(self) -> dict[tuple[Any, Any], CauseStepTable]:
        tables: dict[tuple[Any, Any], CauseStepTable] = {}
        for cause, table in self.overall.items():
            tables[(None, cause)] = table
        for group, cause_tables in self.by_group.items():
            for cause, table in cause_tables.items():
                tables[(group, cause)] = table
        return tables

    def table(self, cause: Any, group: Any = None) -> CauseStepTable:
        if group is None:
            if cause not in self.overall:
                raise CompetingRiskError(f"unknown cause code {cause!r}")
            return self.overall[cause]
        if group not in self.by_group:
            raise CompetingRiskError(f"unknown group label {group!r}")
        cause_tables = self.by_group[group]
        if cause not in cause_tables:
            raise CompetingRiskError(f"cause {cause!r} is absent from group {group!r}")
        return cause_tables[cause]

    def evaluate(self, time: Any, group: Any = None) -> CIFEvaluation:
        when = _finite_float(time, "time")
        if group is None:
            cause_tables = self.overall
            survival_index = bisect_right(self.survival_times, when) - 1
            survival = 1.0 if survival_index < 0 else float(self.survival[survival_index])
        else:
            if group not in self.by_group:
                raise CompetingRiskError(f"unknown group label {group!r}")
            cause_tables = self.by_group[group]
            survival = None

        cif_values: dict[Any, float] = {}
        variance_values: dict[Any, float] = {}
        for cause, table in cause_tables.items():
            value, variance = table.value_at(when)
            cif_values[cause] = value
            variance_values[cause] = variance

        total = math.fsum(cif_values.values())
        if survival is None:
            survival = max(0.0, min(1.0, 1.0 - total))
        conservation_error = abs(total - (1.0 - survival))
        return CIFEvaluation(
            time=when,
            cif=cif_values,
            variance=variance_values,
            total_failure_probability=total,
            survival=survival,
            conservation_error=conservation_error,
        )

    def to_dict(self) -> dict[str, Any]:
        return {
            "causes": list(self.causes),
            "groups": list(self.groups),
            "overall": {str(cause): table.to_dict() for cause, table in self.overall.items()},
            "by_group": {
                str(group): {str(cause): table.to_dict() for cause, table in tables.items()}
                for group, tables in self.by_group.items()
            },
            "tests": {str(cause): test.to_dict() for cause, test in self.tests.items()},
            "survival_times": self.survival_times.tolist(),
            "survival": self.survival.tolist(),
            "conservation_error": self.conservation_error,
            "elapsed_seconds": self.elapsed_seconds,
        }

    @property
    def cif_tables(self) -> dict[Any, CauseStepTable]:
        return self.overall

    @property
    def variance_tables(self) -> dict[Any, array[float]]:
        return {cause: table.variance for cause, table in self.overall.items()}

    @property
    def test_results(self) -> dict[Any, GrayTestResult]:
        return self.tests

    @property
    def gray_tests(self) -> dict[Any, GrayTestResult]:
        return self.tests

    @property
    def group_tables(self) -> dict[Any, dict[Any, CauseStepTable]]:
        return self.by_group

    def __getitem__(self, key: str) -> Any:
        if key in ("overall", "cif", "cif_tables", "tables"):
            return self.overall
        if key in ("by_group", "group_tables", "group_results"):
            return self.by_group
        if key in ("tests", "test_results", "gray_tests"):
            return self.tests
        if key in ("causes",):
            return self.causes
        if key in ("groups",):
            return self.groups
        raise KeyError(key)


class _CurveState:
    __slots__ = (
        "cif",
        "survival",
        "variance_survival",
        "variance_cif",
        "covariance_cif_survival",
        "tables",
        "max_gap",
        "grid_times",
        "grid_survival",
    )

    def __init__(self, causes: Sequence[Any], record_grid: bool = False) -> None:
        cause_count = len(causes)
        self.cif = [0.0] * cause_count
        self.survival = 1.0
        self.variance_survival = 0.0
        self.variance_cif = [0.0] * cause_count
        self.covariance_cif_survival = [0.0] * cause_count
        self.tables = [CauseStepTable(cause) for cause in causes]
        self.max_gap = 0.0
        self.grid_times = array("d") if record_grid else None
        self.grid_survival = array("d") if record_grid else None


def _advance_curve(
    state: _CurveState,
    counts: Sequence[int],
    offset: int,
    cause_count: int,
    total_events: int,
    risk_set: int,
    event_time: float,
    compute_variance: bool,
    record_grid: bool,
) -> float:
    if risk_set <= 0:
        raise CompetingRiskError("internal error: non-positive risk set at an event time")

    previous_survival = state.survival
    survival_factor = (risk_set - total_events) / risk_set
    new_survival = previous_survival * survival_factor
    if new_survival < 0.0:
        new_survival = 0.0
    elif new_survival > 1.0:
        new_survival = 1.0

    for cause_index in range(cause_count):
        event_count = counts[offset + cause_index]
        if event_count <= 0:
            continue
        increment = previous_survival * (event_count / risk_set)
        value = state.cif[cause_index] + increment
        if value < state.cif[cause_index]:
            value = state.cif[cause_index]
        if value > 1.0:
            value = 1.0
        state.cif[cause_index] = value

    target_total = 1.0 - new_survival
    current_total = sum(state.cif)
    correction = target_total - current_total
    if correction != 0.0:
        adjustment_cause = max(
            range(cause_count),
            key=lambda index: counts[offset + index],
        )
        adjusted = state.cif[adjustment_cause] + correction
        if adjusted < 0.0:
            adjusted = 0.0
        elif adjusted > 1.0:
            adjusted = 1.0
        state.cif[adjustment_cause] = adjusted

    final_total = sum(state.cif)
    gap = abs(final_total - target_total)
    if gap > state.max_gap:
        state.max_gap = gap
    state.survival = new_survival

    previous_variance_survival = state.variance_survival
    risk_float = float(risk_set)
    denominator_cubed = risk_float * risk_float * risk_float
    variance_q0 = total_events * (risk_set - total_events) / denominator_cubed
    if compute_variance:
        state.variance_survival = max(
            0.0,
            survival_factor * survival_factor * previous_variance_survival
            + previous_survival * previous_survival * variance_q0,
        )

    for cause_index in range(cause_count):
        event_count = counts[offset + cause_index]
        if compute_variance:
            cause_factor = event_count / risk_set
            variance_qk = event_count * (risk_set - event_count) / denominator_cubed
            covariance_qk_q0 = (
                -event_count * (risk_set - total_events) / denominator_cubed
            )
            previous_covariance = state.covariance_cif_survival[cause_index]
            previous_variance = state.variance_cif[cause_index]

            new_covariance = survival_factor * (
                previous_covariance + cause_factor * previous_variance_survival
            ) + previous_survival * previous_survival * covariance_qk_q0
            new_variance = (
                previous_variance
                + 2.0 * cause_factor * previous_covariance
                + cause_factor * cause_factor * previous_variance_survival
                + previous_survival * previous_survival * variance_qk
            )
            if not math.isfinite(new_variance):
                raise CompetingRiskError(
                    "numerical variance became non-finite; check event counts"
                )
            state.covariance_cif_survival[cause_index] = new_covariance
            state.variance_cif[cause_index] = 0.0 if new_variance < 0.0 else new_variance

        if event_count > 0:
            table = state.tables[cause_index]
            table.times.append(event_time)
            table.cif.append(state.cif[cause_index])
            table.variance.append(
                state.variance_cif[cause_index] if compute_variance else 0.0
            )
            table.counts.append(event_count)

    if record_grid and state.grid_times is not None and state.grid_survival is not None:
        state.grid_times.append(event_time)
        state.grid_survival.append(new_survival)

    return gap


def _gray_quadratic_test(
    cause: Any,
    scores: Sequence[float],
    covariance: Sequence[Sequence[float]],
    group_order: Sequence[Any],
) -> GrayTestResult:
    group_count = len(scores)
    if group_count < 2:
        return GrayTestResult(
            cause=cause,
            statistic=0.0,
            df=0,
            p_value=1.0,
            group_order=list(group_order),
            scores=list(scores),
            covariance=[list(row) for row in covariance],
        )

    reference = group_count - 1
    contrast_scores = [
        float(scores[index] - scores[reference]) for index in range(reference)
    ]
    contrast_covariance = [
        [
            float(
                covariance[i][h]
                - covariance[i][reference]
                - covariance[reference][h]
                + covariance[reference][reference]
            )
            for h in range(reference)
        ]
        for i in range(reference)
    ]
    solution = _solve_linear(contrast_covariance, contrast_scores)
    statistic = math.fsum(
        contrast_scores[index] * solution[index] for index in range(reference)
    )
    if statistic < 0.0:
        if statistic > -1e-8:
            statistic = 0.0
        else:
            statistic = 0.0
    df = group_count - 1
    p_value = chi2_sf(statistic, df)
    return GrayTestResult(
        cause=cause,
        statistic=statistic,
        df=df,
        p_value=p_value,
        group_order=list(group_order),
        scores=[float(value) for value in scores],
        covariance=[list(row) for row in covariance],
    )


class CompetingRiskAnalyzer:
    """Streaming analyzer for grouped competing-risk event streams."""

    def __init__(
        self,
        causes: Sequence[Any] | None = None,
        groups: Sequence[Any] | None = None,
        *,
        censor_code: Any = 0,
        max_causes: int = 16,
        compute_variance: bool = True,
        compute_tests: bool = True,
        known_causes: Sequence[Any] | None = None,
        cause_codes: Sequence[Any] | None = None,
        allowed_causes: Sequence[Any] | None = None,
    ) -> None:
        if not isinstance(max_causes, int) or isinstance(max_causes, bool) or max_causes < 1:
            raise CompetingRiskError("max_causes must be a positive integer")
        if causes is None:
            causes = known_causes
            if causes is None:
                causes = cause_codes
            if causes is None:
                causes = allowed_causes
        self.censor_code = censor_code
        self.max_causes = max_causes
        self.compute_variance = compute_variance
        self.compute_tests = compute_tests

        if causes is not None:
            self.cause_labels = list(causes)
            if len(set(map(_label_sort_key, self.cause_labels))) != len(self.cause_labels):
                raise CompetingRiskError("declared cause codes must be unique")
            if len(self.cause_labels) > max_causes:
                raise CompetingRiskError(
                    f"at most {max_causes} competing causes are supported; got {len(self.cause_labels)}"
                )
            self._cause_index = {
                label: index for index, label in enumerate(self.cause_labels)
            }
            self._declared_causes = True
        else:
            self.cause_labels = []
            self._cause_index = {}
            self._declared_causes = False

        self.group_labels: list[Any] = []
        self._group_index: dict[Any, int] = {}
        self._group_entries: list[list[float]] = []
        self._events: list[tuple[float, float, int, int]] = []

        if groups is not None:
            for group in groups:
                self._register_group(group)

    def _register_group(self, group: Any) -> int:
        try:
            group_id = self._group_index.get(group)
        except TypeError as exc:
            raise CompetingRiskError(f"group label must be hashable; got {group!r}") from exc
        if group_id is None:
            group_id = len(self.group_labels)
            try:
                self._group_index[group] = group_id
            except TypeError as exc:
                raise CompetingRiskError(f"group label must be hashable; got {group!r}") from exc
            self.group_labels.append(group)
            self._group_entries.append([])
        return group_id

    def _register_cause(self, cause: Any) -> int:
        if self._declared_causes:
            try:
                return self._cause_index[cause]
            except KeyError as exc:
                raise CompetingRiskError(
                    f"unknown cause code {cause!r}; allowed causes are {self.cause_labels!r}"
                ) from exc
            except TypeError as exc:
                raise CompetingRiskError(f"cause code must be hashable; got {cause!r}") from exc

        try:
            if cause in self._cause_index:
                return self._cause_index[cause]
        except TypeError as exc:
            raise CompetingRiskError(f"cause code must be hashable; got {cause!r}") from exc
        if len(self.cause_labels) >= self.max_causes:
            raise CompetingRiskError(
                f"at most {self.max_causes} competing causes are supported; "
                f"new cause {cause!r} was rejected"
            )
        cause_id = len(self.cause_labels)
        self._cause_index[cause] = cause_id
        self.cause_labels.append(cause)
        return cause_id

    def add(
        self,
        group: Any,
        time: Any,
        cause: Any = 0,
        entry: Any = 0.0,
        *,
        event: bool | None = None,
    ) -> None:
        """Add one subject/event in streaming order."""

        observed_time = _finite_float(time, "time")
        entry_time = _finite_float(entry, "entry_time")
        if entry_time > observed_time:
            raise CompetingRiskError(
                "invalid time interval: entry_time "
                f"{entry_time!r} is greater than observed time {observed_time!r}"
            )

        group_id = self._register_group(group)
        if _is_censored(cause, self.censor_code, event):
            cause_id = -1
        else:
            cause_id = self._register_cause(cause)

        self._events.append((observed_time, entry_time, group_id, cause_id))
        self._group_entries[group_id].append(entry_time)

    def add_censor(self, group: Any, time: Any, entry: Any = 0.0) -> None:
        self.add(group, time, self.censor_code, entry, event=False)

    def add_event(
        self,
        group: Any,
        time: Any,
        cause: Any,
        entry: Any = 0.0,
    ) -> None:
        self.add(group, time, cause, entry, event=True)

    def add_record(self, record: Any) -> None:
        """Add a mapping or positional tuple record.

        Mapping keys accepted include ``group``, ``time``, ``cause`` and
        ``entry`` plus common aliases.  Positional tuples are
        ``(group, time, cause, entry)`` or ``(time, cause)``.
        """

        if isinstance(record, Mapping):
            group = _mapping_first(
                record, ("group", "group_id", "group_label", "group_name", "cluster")
            )
            time_value = _mapping_first(
                record,
                ("time", "t", "observed_time", "exit_time", "duration", "ftime", "stop", "end_time"),
            )
            cause_value = _mapping_first(
                record,
                ("cause", "cause_code", "cause_id", "reason", "event_type", "status", "fstatus", "event"),
                default=0,
            )
            entry_value = _mapping_first(
                record,
                ("entry", "entry_time", "start", "start_time", "begin", "left_truncation", "entry_time"),
                default=0.0,
            )
            event_value = record.get("event", None)
            if event_value is not None and not isinstance(event_value, bool):
                event_value = bool(event_value)
            self.add(group, time_value, cause_value, entry_value, event=event_value)
            return

        if not isinstance(record, Sequence) or isinstance(record, (str, bytes)):
            raise CompetingRiskError(
                "record must be a mapping or a sequence "
                "(group, time, cause, entry); got "
                f"{type(record).__name__}"
            )

        if len(record) >= 4:
            group, time_value, cause_value, entry_value = record[:4]
        elif len(record) == 3:
            group, time_value, cause_value = record
            entry_value = 0.0
        elif len(record) == 2:
            time_value, cause_value = record
            group = None
            entry_value = 0.0
        else:
            raise CompetingRiskError("positional record must contain two to four fields")
        self.add(group, time_value, cause_value, entry_value)

    def add_many(self, records: Iterable[Any]) -> None:
        for record in records:
            self.add_record(record)

    def add_events(self, records: Iterable[Any]) -> None:
        self.add_many(records)

    def compute(self) -> AnalysisResult:
        return self.fit()

    def run(self) -> AnalysisResult:
        return self.fit()

    def load_arrays(
        self,
        times: Sequence[Any],
        causes: Sequence[Any],
        groups: Sequence[Any] | None = None,
        entries: Sequence[Any] | None = None,
    ) -> "CompetingRiskAnalyzer":
        """Load column-oriented data through the same validation/mapping path."""

        sample_count = len(times)
        if len(causes) != sample_count:
            raise CompetingRiskError(
                f"times and causes have different lengths: {sample_count} != {len(causes)}"
            )
        if groups is None:
            group_values: Sequence[Any] = [None] * sample_count
        else:
            if len(groups) != sample_count:
                raise CompetingRiskError("groups length does not match times length")
            group_values = groups
        if entries is None:
            entry_values: Sequence[Any] = [0.0] * sample_count
        else:
            if len(entries) != sample_count:
                raise CompetingRiskError("entries length does not match times length")
            entry_values = entries

        events = self._events
        group_index = self._group_index
        group_labels = self.group_labels
        group_entries = self._group_entries
        cause_index = self._cause_index
        cause_labels = self.cause_labels
        declared_causes = self._declared_causes
        max_causes = self.max_causes
        censor_code = self.censor_code

        for index in range(sample_count):
            observed_time = _finite_float(times[index], "time")
            entry_time = _finite_float(entry_values[index], "entry_time")
            if entry_time > observed_time:
                raise CompetingRiskError(
                    "invalid time interval: entry_time "
                    f"{entry_time!r} is greater than observed time {observed_time!r}"
                )

            group = group_values[index]
            try:
                group_id = group_index.get(group)
            except TypeError as exc:
                raise CompetingRiskError(f"group label must be hashable; got {group!r}") from exc
            if group_id is None:
                group_id = len(group_labels)
                try:
                    group_index[group] = group_id
                except TypeError as exc:
                    raise CompetingRiskError(
                        f"group label must be hashable; got {group!r}"
                    ) from exc
                group_labels.append(group)
                group_entries.append([])

            cause = causes[index]
            if _is_censored(cause, censor_code, None):
                cause_id = -1
            elif declared_causes:
                try:
                    cause_id = cause_index[cause]
                except KeyError as exc:
                    raise CompetingRiskError(
                        f"unknown cause code {cause!r}; allowed causes are {cause_labels!r}"
                    ) from exc
                except TypeError as exc:
                    raise CompetingRiskError(
                        f"cause code must be hashable; got {cause!r}"
                    ) from exc
            else:
                try:
                    cause_known = cause in cause_index
                except TypeError as exc:
                    raise CompetingRiskError(
                        f"cause code must be hashable; got {cause!r}"
                    ) from exc
                if cause_known:
                    cause_id = cause_index[cause]
                else:
                    if len(cause_labels) >= max_causes:
                        raise CompetingRiskError(
                            f"at most {max_causes} competing causes are supported; "
                            f"new cause {cause!r} was rejected"
                        )
                    cause_id = len(cause_labels)
                    cause_index[cause] = cause_id
                    cause_labels.append(cause)

            events.append((observed_time, entry_time, group_id, cause_id))
            group_entries[group_id].append(entry_time)

        return self

    def fit(self) -> AnalysisResult:
        started = time.perf_counter()
        events = self._events
        if not events:
            raise CompetingRiskError("cannot fit an empty competing-risk stream")
        if not self.cause_labels:
            raise CompetingRiskError(
                "at least one non-censored competing cause is required"
            )

        events.sort()
        sample_count = len(events)
        cause_count = len(self.cause_labels)
        group_count = len(self.group_labels)

        all_entries = sorted(event[1] for event in events)
        for entries in self._group_entries:
            entries.sort()

        overall_state = _CurveState(self.cause_labels, record_grid=True)
        group_states = [_CurveState(self.cause_labels, record_grid=False) for _ in range(group_count)]

        group_past = [0] * group_count
        group_cumulative = [0] * (group_count * cause_count)
        group_cumulative_total = [0] * group_count
        group_censor_total = [0] * group_count
        group_fingerprint = [0] * group_count
        group_risk = [0] * group_count

        flat_counts = [0] * (group_count * cause_count)
        group_censor_counts = [0] * group_count
        group_current_counts = [0] * group_count
        seen_stamp = [0] * group_count

        gray_scores = [[0.0] * cause_count for _ in range(group_count)]
        gray_covariance = [
            [[0.0] * group_count for _ in range(group_count)]
            for _ in range(cause_count)
        ]
        augmentation = [0.0] * group_count
        proportions = [0.0] * group_count
        touched_groups: list[int] = []
        touched_pairs: list[int] = []
        global_counts = [0] * cause_count

        conservation_error = 0.0
        position = 0
        time_rank = 0

        while position < sample_count:
            event_time = events[position][0]
            end = position + 1
            while end < sample_count and events[end][0] == event_time:
                end += 1

            stamp = time_rank + 1
            touched_groups.clear()
            touched_pairs.clear()
            for cause_index in range(cause_count):
                global_counts[cause_index] = 0
            has_failure = False

            for index in range(position, end):
                _, entry_time, group_id, cause_id = events[index]
                if seen_stamp[group_id] != stamp:
                    seen_stamp[group_id] = stamp
                    touched_groups.append(group_id)
                    group_current_counts[group_id] = 0
                    group_censor_counts[group_id] = 0

                group_current_counts[group_id] += 1
                fingerprint = (
                    group_fingerprint[group_id] * _FP_PRIME
                    + time_rank * 100_003
                    + (cause_id + 1)
                ) & _FP_MASK
                group_fingerprint[group_id] = fingerprint

                if cause_id < 0:
                    group_censor_counts[group_id] += 1
                    group_censor_total[group_id] += 1
                else:
                    has_failure = True
                    global_counts[cause_id] += 1
                    base = group_id * cause_count + cause_id
                    if flat_counts[base] == 0:
                        touched_pairs.append(base)
                    flat_counts[base] += 1

            global_risk = bisect_right(all_entries, event_time) - position
            global_total = sum(global_counts)

            if global_total > 0:
                gap = _advance_curve(
                    overall_state,
                    global_counts,
                    0,
                    cause_count,
                    global_total,
                    global_risk,
                    event_time,
                    self.compute_variance,
                    True,
                )
                if gap > conservation_error:
                    conservation_error = gap

            if has_failure:
                for group_id in range(group_count):
                    group_risk[group_id] = (
                        bisect_right(self._group_entries[group_id], event_time)
                        - group_past[group_id]
                    )

                for group_id in touched_groups:
                    base = group_id * cause_count
                    group_total = 0
                    for cause_id in range(cause_count):
                        group_total += flat_counts[base + cause_id]
                    if group_total > 0:
                        gap = _advance_curve(
                            group_states[group_id],
                            flat_counts,
                            base,
                            cause_count,
                            group_total,
                            group_risk[group_id],
                            event_time,
                            self.compute_variance,
                            False,
                        )
                        if gap > conservation_error:
                            conservation_error = gap

                if self.compute_tests and group_count > 1:
                    self._accumulate_gray(
                        event_time,
                        global_counts,
                        flat_counts,
                        cause_count,
                        group_count,
                        group_risk,
                        group_cumulative,
                        group_cumulative_total,
                        gray_scores,
                        gray_covariance,
                        augmentation,
                        proportions,
                    )

            for group_id in touched_groups:
                group_past[group_id] += group_current_counts[group_id]

            for base in touched_pairs:
                group_id = base // cause_count
                group_cumulative[base] += flat_counts[base]
                group_cumulative_total[group_id] += flat_counts[base]
                flat_counts[base] = 0

            for group_id in touched_groups:
                group_censor_counts[group_id] = 0
                group_current_counts[group_id] = 0

            position = end
            time_rank += 1

        for state in group_states:
            if state.max_gap > conservation_error:
                conservation_error = state.max_gap
        if overall_state.max_gap > conservation_error:
            conservation_error = overall_state.max_gap

        gray_order = sorted(
            range(group_count),
            key=lambda group_id: (
                len(self._group_entries[group_id]),
                group_censor_total[group_id],
                tuple(group_cumulative[group_id * cause_count:(group_id + 1) * cause_count]),
                group_fingerprint[group_id],
                _label_sort_key(self.group_labels[group_id]),
            ),
        )
        ordered_group_labels = [self.group_labels[group_id] for group_id in gray_order]

        tests: dict[Any, GrayTestResult] = {}
        if self.compute_tests:
            for cause_id, cause_label in enumerate(self.cause_labels):
                ordered_scores = [gray_scores[group_id][cause_id] for group_id in gray_order]
                ordered_covariance = [
                    [gray_covariance[cause_id][old_group][new_group] for new_group in gray_order]
                    for old_group in gray_order
                ]
                tests[cause_label] = _gray_quadratic_test(
                    cause_label,
                    ordered_scores,
                    ordered_covariance,
                    ordered_group_labels,
                )

        overall_tables = {
            cause: overall_state.tables[cause_id]
            for cause_id, cause in enumerate(self.cause_labels)
        }
        by_group: dict[Any, dict[Any, CauseStepTable]] = {}
        for group_id, group_label in enumerate(self.group_labels):
            by_group[group_label] = {
                cause: group_states[group_id].tables[cause_id]
                for cause_id, cause in enumerate(self.cause_labels)
            }

        elapsed = time.perf_counter() - started
        return AnalysisResult(
            causes=list(self.cause_labels),
            groups=list(self.group_labels),
            overall=overall_tables,
            by_group=by_group,
            tests=tests,
            survival_times=overall_state.grid_times or array("d"),
            survival=overall_state.grid_survival or array("d"),
            conservation_error=conservation_error,
            elapsed_seconds=elapsed,
            max_causes=self.max_causes,
        )

    @staticmethod
    def _accumulate_gray(
        event_time: float,
        global_counts: Sequence[int],
        flat_counts: Sequence[int],
        cause_count: int,
        group_count: int,
        group_risk: Sequence[int],
        group_cumulative: Sequence[int],
        group_cumulative_total: Sequence[int],
        gray_scores: list[list[float]],
        gray_covariance: list[list[list[float]]],
        augmentation: list[float],
        proportions: list[float],
    ) -> None:
        for cause_id in range(cause_count):
            event_total = global_counts[cause_id]
            if event_total == 0:
                continue

            augmented_total = 0
            for group_id in range(group_count):
                augmented_risk = (
                    group_risk[group_id]
                    + group_cumulative_total[group_id]
                    - group_cumulative[group_id * cause_count + cause_id]
                )
                if augmented_risk < 0:
                    augmented_risk = 0
                augmentation[group_id] = float(augmented_risk)
                augmented_total += augmented_risk

            if augmented_total <= 0:
                continue

            risk_float = float(augmented_total)
            finite_population_factor = (
                event_total * (risk_float - event_total) / (risk_float - 1.0)
                if risk_float > 1.0
                else 0.0
            )

            for group_id in range(group_count):
                proportion = augmentation[group_id] / risk_float
                proportions[group_id] = proportion
                group_events = flat_counts[group_id * cause_count + cause_id]
                gray_scores[group_id][cause_id] += (
                    group_events - event_total * proportion
                )

            covariance = gray_covariance[cause_id]
            for group_id in range(group_count):
                proportion_g = proportions[group_id]
                covariance_row = covariance[group_id]
                for other_group in range(group_count):
                    proportion_h = proportions[other_group]
                    cell = (
                        (1.0 if group_id == other_group else 0.0) * proportion_g
                        - proportion_g * proportion_h
                    )
                    covariance_row[other_group] += finite_population_factor * cell


CompetingRiskStream = CompetingRiskAnalyzer


def _mapping_first(record: Mapping[str, Any], keys: Sequence[str], default: Any = None) -> Any:
    for key in keys:
        if key in record and record[key] is not None:
            return record[key]
    if default is not None:
        return default
    raise CompetingRiskError(f"record is missing any of the required keys {list(keys)!r}")


def analyze_records(records: Iterable[Any], **options: Any) -> AnalysisResult:
    analyzer = CompetingRiskAnalyzer(**options)
    analyzer.add_many(records)
    return analyzer.fit()


def analyze_arrays(
    times: Sequence[Any],
    causes: Sequence[Any],
    groups: Sequence[Any] | None = None,
    entries: Sequence[Any] | None = None,
    **options: Any,
) -> AnalysisResult:
    if not hasattr(times, "__len__") or not hasattr(causes, "__len__"):
        raise CompetingRiskError("times and causes must be array-like sequences")
    sample_count = len(times)
    if len(causes) != sample_count:
        raise CompetingRiskError(
            f"times and causes have different lengths: {sample_count} != {len(causes)}"
        )
    if groups is None:
        group_values: Sequence[Any] = [None] * sample_count
    else:
        if hasattr(groups, "__len__") and len(groups) != sample_count:
            raise CompetingRiskError("groups length does not match times length")
        group_values = groups
    if entries is None:
        entry_values: Sequence[Any] = [0.0] * sample_count
    else:
        if hasattr(entries, "__len__") and len(entries) != sample_count:
            raise CompetingRiskError("entries length does not match times length")
        entry_values = entries

    known_causes = options.pop("known_causes", None)
    analyzer = CompetingRiskAnalyzer(causes=known_causes, **options)
    analyzer.load_arrays(times, causes, group_values, entry_values)
    return analyzer.fit()


def analyze(
    records: Iterable[Any] | None = None,
    *,
    times: Sequence[Any] | None = None,
    causes: Sequence[Any] | None = None,
    groups: Sequence[Any] | None = None,
    entries: Sequence[Any] | None = None,
    **options: Any,
) -> AnalysisResult:
    if times is not None:
        if causes is None:
            raise CompetingRiskError("causes are required when times are supplied")
        return analyze_arrays(times, causes, groups, entries, **options)
    if records is None:
        raise CompetingRiskError("supply either records or times/causes")
    return analyze_records(records, **options)


cuminc = analyze_arrays
compute_competing_risks = analyze
calculate_cumulative_incidence = analyze_arrays
cumulative_incidence = analyze_arrays
CompetingRiskModel = CompetingRiskAnalyzer
CompetingRiskEstimator = CompetingRiskAnalyzer
CompetingRisks = CompetingRiskAnalyzer
CompetingRiskCIF = CompetingRiskAnalyzer
CIFAnalyzer = CompetingRiskAnalyzer
GrayTest = GrayTestResult


def gray_test(
    time: Sequence[Any],
    status: Sequence[Any],
    group: Sequence[Any] | None = None,
    entry: Sequence[Any] | None = None,
    *,
    cause: Any = None,
    **options: Any,
) -> GrayTestResult:
    """Convenience Gray test for one cause from column-oriented data."""

    options.setdefault("compute_tests", True)
    result = analyze_arrays(time, status, group, entry, **options)
    if cause is None:
        if not result.tests:
            raise CompetingRiskError("no failure causes were found")
        cause = result.causes[0]
    if cause not in result.tests:
        raise CompetingRiskError(f"unknown cause code {cause!r}")
    return result.tests[cause]


gray_k_sample_test = gray_test
