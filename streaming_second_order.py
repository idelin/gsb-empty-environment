"""Numerically stable streaming weighted second-order statistics.

The module uses a weighted Welford recurrence for the mean and the centered
weighted cross-product matrix.  Only the dimension-sized mean vector and a
dimension-by-dimension matrix are retained, so memory is O(dimension**2) and
independent of the number of observations.

The default covariance is the reliability-weighted unbiased estimator:

    C = W / (W**2 - sum(w_i**2)) * sum_i w_i (x_i - mean)(x_i - mean)^T

For unit weights this is exactly the usual sample covariance with denominator
n - 1.  ``correction="population"`` returns the weighted second moment about
the weighted mean divided by W.  ``correction="frequency"`` is useful when
weights are integer replicate counts and uses denominator W - ddof.
"""

from __future__ import annotations

import json
import math
import operator
from collections.abc import Iterable, Iterator
from itertools import repeat
from typing import Any, Optional, Sequence

__all__ = [
    "StreamStatsError",
    "DimensionMismatchError",
    "InvalidObservationError",
    "InsufficientStatisticsError",
    "NumericalOverflowError",
    "CorrelationMatrix",
    "MeanVector",
    "WeightedCovarianceAccumulator",
    "StreamingSecondOrderStats",
    "StreamingCovariance",
    "OnlineWeightedCovariance",
    "symmetric_eigenvalues",
    "jacobi_eigen_decomposition",
    "psd_project",
    "compute_streaming_matrices",
]

_RELIABILITY = "reliability"
_POPULATION = "population"
_FREQUENCY = "frequency"
_VALID_CORRECTIONS = (_RELIABILITY, _POPULATION, _FREQUENCY)


class StreamStatsError(ValueError):
    """Base class for streaming statistics errors."""


class DimensionMismatchError(StreamStatsError):
    """Raised when an observation or merged state has the wrong dimension."""


class InvalidObservationError(StreamStatsError):
    """Raised for non-finite values, bad weights, or malformed observations."""


class InsufficientStatisticsError(StreamStatsError):
    """Raised when an unbiased matrix cannot be estimated from the state."""


class NumericalOverflowError(StreamStatsError):
    """Raised when a required finite statistic overflows floating point."""


class MeanVector(list):
    """A mean vector that also supports the common ``mean()`` call style."""

    def __call__(self) -> list[float]:
        return list(self)


class CorrelationMatrix(list):
    """A correlation matrix with explicit zero-variance column metadata."""

    def __init__(self, rows: Sequence[Sequence[Optional[float]]], zero_variance_mask: Sequence[bool]):
        super().__init__(rows)
        self.zero_variance_mask = tuple(bool(flag) for flag in zero_variance_mask)
        self.zero_variance_columns = tuple(
            index for index, flag in enumerate(self.zero_variance_mask) if flag
        )
        self.constant_columns = self.zero_variance_columns

    @property
    def has_zero_variance_columns(self) -> bool:
        return bool(self.zero_variance_columns)

    def masked_copy(self) -> list[list[Optional[float]]]:
        return [list(row) for row in self]


def _finite_float(value: Any, label: str) -> float:
    try:
        result = float(value)
    except (TypeError, ValueError, OverflowError) as exc:
        raise InvalidObservationError(f"{label} must be a finite number; got {value!r}") from exc
    if not math.isfinite(result):
        raise InvalidObservationError(f"{label} must be finite; got {value!r}")
    return result


def _valid_weight(weight: Any) -> float:
    result = _finite_float(weight, "weight")
    if result <= 0.0:
        raise InvalidObservationError(f"weight must be strictly positive; got {weight!r}")
    return result


def _coerce_vector(observation: Any, dimension: int, label: str) -> list[float]:
    if isinstance(observation, (str, bytes, bytearray)):
        raise InvalidObservationError(f"{label} must be a sequence of {dimension} numbers")
    try:
        raw_values = list(observation)
    except TypeError as exc:
        raise InvalidObservationError(f"{label} must be a sequence of {dimension} numbers") from exc
    if len(raw_values) != dimension:
        raise DimensionMismatchError(
            f"{label} has dimension {len(raw_values)}; expected {dimension}"
        )
    return [_finite_float(value, f"{label}[{index}]") for index, value in enumerate(raw_values)]


def _weight_stream(weights: Any) -> tuple[Iterator[float], bool]:
    if weights is None:
        return repeat(1.0), False
    if isinstance(weights, bool):
        return repeat(_valid_weight(weights)), False
    if isinstance(weights, (int, float)):
        return repeat(_valid_weight(weights)), False
    try:
        scalar_weight = _valid_weight(weights)
    except InvalidObservationError:
        try:
            return iter(weights), True
        except TypeError as exc:
            raise InvalidObservationError("weights must be a positive number or an iterable") from exc
    return repeat(scalar_weight), False


def _jacobi_symmetric(
    matrix: Sequence[Sequence[float]],
    *,
    max_rotations: Optional[int] = None,
    want_vectors: bool = False,
) -> tuple[list[float], Optional[list[list[float]]]]:
    n = len(matrix)
    if n == 0:
        raise StreamStatsError("matrix must be non-empty")
    if any(len(row) != n for row in matrix):
        raise DimensionMismatchError("Jacobi decomposition requires a square matrix")

    a = [[float(matrix[i][j]) for j in range(n)] for i in range(n)]
    vectors = (
        [[1.0 if i == j else 0.0 for j in range(n)] for i in range(n)]
        if want_vectors
        else None
    )

    scale = max((abs(a[i][j]) for i in range(n) for j in range(n)), default=1.0)
    convergence = 1.0e-15 * max(1.0, scale)
    if max_rotations is None:
        max_rotations = max(200, 40 * n)

    for _ in range(max_rotations):
        p = -1
        q = -1
        largest = 0.0
        for i in range(n):
            row = a[i]
            for j in range(i + 1, n):
                candidate = abs(row[j])
                if candidate > largest:
                    largest = candidate
                    p, q = i, j

        if p < 0 or largest <= convergence:
            break

        app = a[p][p]
        aqq = a[q][q]
        apq = a[p][q]
        theta = (aqq - app) / (2.0 * apq)
        if theta == 0.0:
            tangent = 1.0
        else:
            tangent = math.copysign(1.0, theta) / (
                abs(theta) + math.sqrt(1.0 + theta * theta)
            )
        cosine = 1.0 / math.sqrt(1.0 + tangent * tangent)
        sine = tangent * cosine

        for k in range(n):
            if k == p or k == q:
                continue
            akp = a[k][p]
            akq = a[k][q]
            new_p = cosine * akp - sine * akq
            new_q = sine * akp + cosine * akq
            a[k][p] = new_p
            a[p][k] = new_p
            a[k][q] = new_q
            a[q][k] = new_q

        a[p][p] = (
            cosine * cosine * app
            - 2.0 * sine * cosine * apq
            + sine * sine * aqq
        )
        a[q][q] = (
            sine * sine * app
            + 2.0 * sine * cosine * apq
            + cosine * cosine * aqq
        )
        a[p][q] = 0.0
        a[q][p] = 0.0

        if vectors is not None:
            for k in range(n):
                vkp = vectors[k][p]
                vkq = vectors[k][q]
                vectors[k][p] = cosine * vkp - sine * vkq
                vectors[k][q] = sine * vkp + cosine * vkq

    return [a[i][i] for i in range(n)], vectors


def symmetric_eigenvalues(matrix: Sequence[Sequence[float]]) -> list[float]:
    """Return approximate eigenvalues of a symmetric matrix using Jacobi rotations."""
    eigenvalues, _ = _jacobi_symmetric(matrix, want_vectors=False)
    return eigenvalues


def jacobi_eigen_decomposition(
    matrix: Sequence[Sequence[float]],
) -> tuple[list[float], list[list[float]]]:
    """Return ``(eigenvalues, eigenvectors)``; columns of ``eigenvectors`` are vectors."""
    eigenvalues, vectors = _jacobi_symmetric(matrix, want_vectors=True)
    assert vectors is not None
    return eigenvalues, vectors


def psd_project(matrix: Sequence[Sequence[float]], floor: float = 0.0) -> list[list[float]]:
    """Clip negative eigenvalues at ``floor`` and reconstruct a symmetric PSD matrix."""
    eigenvalues, vectors = jacobi_eigen_decomposition(matrix)
    n = len(matrix)
    result = [[0.0] * n for _ in range(n)]
    for i in range(n):
        for j in range(n):
            result[i][j] = math.fsum(
                vectors[i][k] * max(eigenvalues[k], floor) * vectors[j][k]
                for k in range(n)
            )
    for i in range(n):
        for j in range(i + 1, n):
            average = 0.5 * (result[i][j] + result[j][i])
            result[i][j] = average
            result[j][i] = average
    return result


def _repair_psd(
    matrix: list[list[float]], negative_tolerance: float
) -> tuple[list[list[float]], bool]:
    eigenvalues, _ = _jacobi_symmetric(matrix, want_vectors=False)
    if min(eigenvalues) >= -negative_tolerance:
        return matrix, False
    return psd_project(matrix, 0.0), True


class WeightedCovarianceAccumulator:
    """Streaming weighted mean, centered second moment, covariance, and correlation.

    Parameters
    ----------
    dimension:
        Fixed number of columns.
    correction:
        One of ``"reliability"`` (default, weighted unbiased), ``"population"``,
        or ``"frequency"``.
    ddof:
        Degrees of freedom used by ``correction="frequency"``.
    psd_tolerance:
        Absolute eigenvalue noise threshold.  Matrices with a smaller negative
        Jacobi eigenvalue are left untouched; severe roundoff is projected.
    """

    def __init__(
        self,
        dimension: int,
        *,
        correction: str = _RELIABILITY,
        ddof: float = 1.0,
        psd_tolerance: float = 1.0e-12,
    ) -> None:
        dimension_value = int(operator.index(dimension))
        if dimension_value < 1:
            raise ValueError("dimension must be a positive integer")
        if correction not in _VALID_CORRECTIONS:
            raise ValueError(
                f"correction must be one of {_VALID_CORRECTIONS}; got {correction!r}"
            )
        ddof_value = _finite_float(ddof, "ddof")
        if ddof_value < 0.0:
            raise ValueError("ddof must be non-negative")
        psd_tolerance_value = _finite_float(psd_tolerance, "psd_tolerance")
        if psd_tolerance_value < 0.0:
            raise ValueError("psd_tolerance must be non-negative")

        self._dimension = dimension_value
        self._correction = correction
        self._ddof = ddof_value
        self._psd_tolerance = psd_tolerance_value
        self._count = 0
        self._weight_sum = 0.0
        self._weight_square_sum = 0.0
        self._origin: Optional[list[float]] = None
        self._mean = [0.0] * dimension_value
        self._moment = [0.0] * (dimension_value * dimension_value)

    @property
    def dimension(self) -> int:
        return self._dimension

    @property
    def observation_count(self) -> int:
        return self._count

    @property
    def count(self) -> int:
        return self._count

    @property
    def total_weight(self) -> float:
        return self._weight_sum

    @property
    def weight_sum(self) -> float:
        return self._weight_sum

    @property
    def weight_square_sum(self) -> float:
        return self._weight_square_sum

    @property
    def correction(self) -> str:
        return self._correction

    @property
    def mean(self) -> MeanVector:
        return MeanVector(self.mean_vector())

    def mean_vector(self) -> list[float]:
        if self._origin is None:
            return [0.0] * self._dimension
        return [self._origin[index] + self._mean[index] for index in range(self._dimension)]

    def add(self, observation: Sequence[float], weight: float = 1.0) -> "WeightedCovarianceAccumulator":
        """Validate and incorporate one weighted observation atomically."""
        values = _coerce_vector(observation, self._dimension, "observation")
        weight_value = _valid_weight(weight)
        self._apply_validated(values, weight_value)
        return self

    def update(
        self,
        observations: Iterable[Sequence[float]],
        weights: Optional[Any] = None,
    ) -> "WeightedCovarianceAccumulator":
        """Incorporate a stream or block; a failure rolls back the whole call."""
        if isinstance(observations, (str, bytes, bytearray)):
            raise InvalidObservationError("observations must be an iterable of vectors")

        try:
            rows = iter(observations)
        except TypeError as exc:
            raise InvalidObservationError("observations must be an iterable of vectors") from exc
        weight_iterator, finite_weight_sequence = _weight_stream(weights)
        snapshot = self._snapshot()

        try:
            for observation in rows:
                try:
                    weight = next(weight_iterator)
                except StopIteration as exc:
                    raise InvalidObservationError(
                        "weights has fewer entries than observations"
                    ) from exc
                values = _coerce_vector(observation, self._dimension, "observation")
                weight_value = _valid_weight(weight)
                self._apply_validated(values, weight_value)

            if finite_weight_sequence:
                try:
                    extra_weight = next(weight_iterator)
                except StopIteration:
                    pass
                else:
                    raise InvalidObservationError(
                        f"weights has an extra entry {extra_weight!r} for the observations"
                    )
        except Exception:
            self._restore_snapshot(snapshot)
            raise

        return self

    def merge(self, other: "WeightedCovarianceAccumulator") -> "WeightedCovarianceAccumulator":
        """Merge another accumulator's sufficient statistics into this one."""
        if not isinstance(other, WeightedCovarianceAccumulator):
            raise TypeError(
                "can only merge WeightedCovarianceAccumulator instances; "
                f"got {type(other).__name__}"
            )
        if other._dimension != self._dimension:
            raise DimensionMismatchError(
                f"cannot merge dimension {other._dimension} into dimension {self._dimension}"
            )
        if other._count == 0:
            return self

        if self._count == 0:
            self._count = other._count
            self._weight_sum = other._weight_sum
            self._weight_square_sum = other._weight_square_sum
            self._origin = other._origin.copy() if other._origin is not None else None
            self._mean = other._mean.copy()
            self._moment = other._moment.copy()
            return self

        weight_a = self._weight_sum
        weight_b = other._weight_sum
        total_weight = weight_a + weight_b
        if not math.isfinite(total_weight):
            raise NumericalOverflowError("merged total weight is not finite")

        other_mean_in_target = [
            other._mean[index]
            + (other._origin[index] - self._origin[index])
            for index in range(self._dimension)
        ]
        shift = [
            other_mean_in_target[index] - self._mean[index]
            for index in range(self._dimension)
        ]
        between_scale = weight_a * weight_b / total_weight
        merged_mean = [
            (
                weight_a * self._mean[index]
                + weight_b * other_mean_in_target[index]
            )
            / total_weight
            for index in range(self._dimension)
        ]

        moment = self._moment
        other_moment = other._moment
        dimension = self._dimension
        for i in range(dimension):
            base = i * dimension
            shift_i = shift[i]
            for j in range(i, dimension):
                index = base + j
                between = between_scale * shift_i * shift[j]
                moment[index] = moment[index] + other_moment[index] + between

        self._mean = merged_mean
        self._weight_sum = total_weight
        self._weight_square_sum += other._weight_square_sum
        self._count += other._count
        return self

    def merge_many(
        self, accumulators: Iterable["WeightedCovarianceAccumulator"]
    ) -> "WeightedCovarianceAccumulator":
        for accumulator in accumulators:
            self.merge(accumulator)
        return self

    @classmethod
    def merge_all(
        cls, accumulators: Iterable["WeightedCovarianceAccumulator"]
    ) -> "WeightedCovarianceAccumulator":
        accumulator_list = list(accumulators)
        if not accumulator_list:
            raise InsufficientStatisticsError("cannot merge an empty sequence of accumulators")
        result = cls(accumulator_list[0]._dimension)
        for accumulator in accumulator_list:
            result.merge(accumulator)
        return result

    @classmethod
    def from_rows(
        cls,
        dimension: int,
        observations: Iterable[Sequence[float]],
        weights: Optional[Any] = None,
        **options: Any,
    ) -> "WeightedCovarianceAccumulator":
        accumulator = cls(dimension, **options)
        accumulator.update(observations, weights)
        return accumulator

    def copy(self) -> "WeightedCovarianceAccumulator":
        result = type(self)(
            self._dimension,
            correction=self._correction,
            ddof=self._ddof,
            psd_tolerance=self._psd_tolerance,
        )
        result._count = self._count
        result._weight_sum = self._weight_sum
        result._weight_square_sum = self._weight_square_sum
        result._origin = self._origin.copy() if self._origin is not None else None
        result._mean = self._mean.copy()
        result._moment = self._moment.copy()
        return result

    def covariance_matrix(
        self,
        *,
        correction: Optional[str] = None,
        psd_guard: bool = True,
    ) -> list[list[float]]:
        """Export the weighted unbiased (or selected) covariance matrix."""
        covariance, _ = self._covariance_state(correction, psd_guard)
        return covariance

    def covariance(
        self,
        *,
        correction: Optional[str] = None,
        psd_guard: bool = True,
    ) -> list[list[float]]:
        return self.covariance_matrix(correction=correction, psd_guard=psd_guard)

    cov = covariance

    def correlation_matrix(
        self,
        *,
        constant_fill: Optional[float] = 0.0,
        clip: bool = True,
        psd_guard: bool = True,
    ) -> CorrelationMatrix:
        """Export Pearson correlations.

        Valid columns have exact diagonal ``1.0``.  Entries involving a
        zero-variance column are ``constant_fill`` (default safe ``0.0``);
        pass ``constant_fill=None`` to obtain ``None`` markers.  The
        ``zero_variance_columns`` attribute always identifies those columns.
        """
        covariance, zero_variance_mask = self._covariance_state(
            None, psd_guard=psd_guard
        )
        dimension = self._dimension
        matrix: list[list[Optional[float]]] = [[0.0] * dimension for _ in range(dimension)]

        for i in range(dimension):
            matrix[i][i] = 1.0

        for i in range(dimension):
            variance_i = covariance[i][i]
            for j in range(i + 1, dimension):
                if zero_variance_mask[i] or zero_variance_mask[j]:
                    value: Optional[float] = (
                        None if constant_fill is None else float(constant_fill)
                    )
                else:
                    denominator = math.sqrt(max(0.0, variance_i * covariance[j][j]))
                    if denominator == 0.0 or not math.isfinite(denominator):
                        zero_variance_mask[i] = True
                        zero_variance_mask[j] = True
                        value = None if constant_fill is None else float(constant_fill)
                    else:
                        value = covariance[i][j] / denominator
                        if clip:
                            if value > 1.0:
                                value = 1.0
                            elif value < -1.0:
                                value = -1.0
                matrix[i][j] = value
                matrix[j][i] = value

        return CorrelationMatrix(matrix, zero_variance_mask)

    def correlation(
        self,
        *,
        constant_fill: Optional[float] = 0.0,
        clip: bool = True,
        psd_guard: bool = True,
    ) -> CorrelationMatrix:
        return self.correlation_matrix(
            constant_fill=constant_fill, clip=clip, psd_guard=psd_guard
        )

    corr = correlation

    def matrices(self) -> tuple[list[float], list[list[float]], CorrelationMatrix]:
        return self.mean_vector(), self.covariance_matrix(), self.correlation_matrix()

    def to_dict(self) -> dict[str, Any]:
        return {
            "version": 1,
            "dimension": self._dimension,
            "count": self._count,
            "weight_sum": self._weight_sum,
            "weight_square_sum": self._weight_square_sum,
            "origin": self._origin.copy() if self._origin is not None else None,
            "mean": self._mean.copy(),
            "moment": self._moment.copy(),
            "correction": self._correction,
            "ddof": self._ddof,
            "psd_tolerance": self._psd_tolerance,
        }

    def to_json(self) -> str:
        return json.dumps(self.to_dict(), separators=(",", ":"), allow_nan=False)

    @classmethod
    def from_dict(cls, state: dict[str, Any]) -> "WeightedCovarianceAccumulator":
        if not isinstance(state, dict):
            raise StreamStatsError("state must be a dictionary")
        try:
            dimension = int(operator.index(state["dimension"]))
            accumulator = cls(
                dimension,
                correction=state.get("correction", _RELIABILITY),
                ddof=state.get("ddof", 1.0),
                psd_tolerance=state.get("psd_tolerance", 1.0e-12),
            )
            mean = [_finite_float(value, "state.mean") for value in state["mean"]]
            moment = [_finite_float(value, "state.moment") for value in state["moment"]]
        except KeyError as exc:
            raise StreamStatsError(f"missing state field: {exc.args[0]}") from exc

        if len(mean) != dimension:
            raise DimensionMismatchError("serialized mean has the wrong dimension")
        if len(moment) != dimension * dimension:
            raise DimensionMismatchError("serialized moment has the wrong size")
        origin_data = state.get("origin")
        if origin_data is None:
            origin = None
        else:
            origin = [_finite_float(value, "state.origin") for value in origin_data]
            if len(origin) != dimension:
                raise DimensionMismatchError("serialized origin has the wrong dimension")

        accumulator._count = int(operator.index(state.get("count", 0)))
        accumulator._weight_sum = _finite_float(state.get("weight_sum", 0.0), "state.weight_sum")
        accumulator._weight_square_sum = _finite_float(
            state.get("weight_square_sum", 0.0), "state.weight_square_sum"
        )
        accumulator._origin = origin
        accumulator._mean = mean
        accumulator._moment = moment
        return accumulator

    @classmethod
    def from_json(cls, text: str) -> "WeightedCovarianceAccumulator":
        try:
            state = json.loads(text)
        except json.JSONDecodeError as exc:
            raise StreamStatsError(f"invalid JSON state: {exc.msg}") from exc
        return cls.from_dict(state)

    def _snapshot(
        self,
    ) -> tuple[int, float, float, list[float], list[float], Optional[list[float]]]:
        return (
            self._count,
            self._weight_sum,
            self._weight_square_sum,
            self._mean.copy(),
            self._moment.copy(),
            self._origin.copy() if self._origin is not None else None,
        )

    def _restore_snapshot(
        self,
        snapshot: tuple[
            int, float, float, list[float], list[float], Optional[list[float]]
        ],
    ) -> None:
        count, weight_sum, weight_square_sum, mean, moment, origin = snapshot
        self._count = count
        self._weight_sum = weight_sum
        self._weight_square_sum = weight_square_sum
        self._origin = origin
        self._mean = mean
        self._moment = moment

    def _apply_validated(self, values: list[float], weight: float) -> None:
        old_weight = self._weight_sum
        new_weight = old_weight + weight
        weight_square = weight * weight
        if not math.isfinite(new_weight) or not math.isfinite(weight_square):
            raise NumericalOverflowError("weight accumulation overflowed floating point range")

        dimension = self._dimension
        if self._origin is None:
            self._origin = values.copy()
        mean_factor = weight / new_weight
            deltas = [0.0] * dimension
        else:
            deltas = []
            for i in range(dimension):
                delta = (values[i] - self._origin[i]) - self._mean[i]
                deltas.append(delta)
                self._mean[i] = self._mean[i] + mean_factor * delta

        moment_factor = weight * old_weight / new_weight
        moment = self._moment
        for i in range(dimension):
            delta_i = deltas[i]
            base = i * dimension
            for j in range(i, dimension):
                index = base + j
                moment[index] += moment_factor * delta_i * deltas[j]

        self._weight_sum = new_weight
        self._weight_square_sum += weight_square
        self._count += 1

    def _covariance_state(
        self, correction: Optional[str], psd_guard: bool
    ) -> tuple[list[list[float]], list[bool]]:
        if self._count == 0 or self._weight_sum <= 0.0:
            raise InsufficientStatisticsError("cannot export statistics from an empty accumulator")

        mode = correction or self._correction
        if mode not in _VALID_CORRECTIONS:
            raise ValueError(
                f"correction must be one of {_VALID_CORRECTIONS}; got {mode!r}"
            )

        if mode == _RELIABILITY:
            denominator = self._weight_sum * self._weight_sum - self._weight_square_sum
            if not math.isfinite(denominator) or denominator <= 0.0:
                raise InsufficientStatisticsError(
                    "weighted unbiased covariance requires at least two positive-weight "
                    "observations with a positive reliability denominator"
                )
            factor = self._weight_sum / denominator
        elif mode == _POPULATION:
            factor = 1.0 / self._weight_sum
        else:
            denominator = self._weight_sum - self._ddof
            if not math.isfinite(denominator) or denominator <= 0.0:
                raise InsufficientStatisticsError(
                    "frequency covariance denominator weight_sum - ddof must be positive"
                )
            factor = 1.0 / denominator

        dimension = self._dimension
        covariance = [[0.0] * dimension for _ in range(dimension)]
        for i in range(dimension):
            covariance[i][i] = factor * self._moment[i * dimension + i]
        for i in range(dimension):
            for j in range(i + 1, dimension):
                value = factor * self._moment[i * dimension + j]
                covariance[i][j] = value
                covariance[j][i] = value

        for row in covariance:
            if not all(math.isfinite(value) for value in row):
                raise NumericalOverflowError("covariance contains a non-finite value")

        zero_variance_mask = [covariance[i][i] == 0.0 for i in range(dimension)]
        if psd_guard:
            covariance, _ = _repair_psd(covariance, self._psd_tolerance)
            for row in covariance:
                if not all(math.isfinite(value) for value in row):
                    raise NumericalOverflowError("PSD repair produced a non-finite value")
        return covariance, zero_variance_mask


StreamingSecondOrderStats = WeightedCovarianceAccumulator
StreamingCovariance = WeightedCovarianceAccumulator
OnlineWeightedCovariance = WeightedCovarianceAccumulator


def compute_streaming_matrices(
    observations: Iterable[Sequence[float]],
    weights: Optional[Any] = None,
    dimension: Optional[int] = None,
    **options: Any,
) -> tuple[list[float], list[list[float]], CorrelationMatrix]:
    """Convenience one-pass helper returning ``(mean, covariance, correlation)``."""
    rows = list(observations)
    if dimension is None:
        if not rows:
            raise InsufficientStatisticsError("dimension is required for empty observations")
        dimension = len(rows[0])
    accumulator = WeightedCovarianceAccumulator(dimension, **options)
    accumulator.update(rows, weights)
    return accumulator.matrices()
