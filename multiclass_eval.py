"""Streaming weighted multiclass evaluation statistics (stdlib only).

This module provides :class:`StreamingMulticlassEvaluator`, a mergeable
accumulator for two online evaluation metrics:

* weighted mean cross-entropy (CE);
* weighted Expected Calibration Error (ECE) with fixed-width confidence bins.

Design guarantees
-----------------

1. Weight-scale invariance: every metric is a ratio of aggregated weighted
   sufficient statistics. Multiplying every positive weight by the same
   positive constant cancels in the ratio. Power-of-two rescaling is bitwise
   identical; arbitrary rescaling only changes the input floats by rounding
   (observed relative differences are at machine epsilon scale).

2. Probability-vector scale invariance: input vectors are normalized with a
   max-ratio stable procedure instead of a naive ``x / sum(x)``. Scaling a
   whole vector by any positive factor before normalization leaves the
   normalized distribution and the cross-entropy unchanged up to rounding.

3. Permutation / shard consistency: every per-sample feature is a pure
   deterministic function of that sample, and every aggregate is an *exact
   rational sum* of the IEEE-754 leaf values (via
   :meth:`float.as_integer_ratio` and arbitrary-precision integers).
   Addition of exact rationals is associative and commutative, so feeding
   samples in any order or merging any partition produces the same internal
   state and therefore bitwise-identical finalized metrics.

Extreme predictions are handled explicitly: a true-class probability that is
exactly zero yields ``inf`` cross-entropy (the mathematically correct value),
and an ``inf``-bearing shard merges deterministically with finite shards.
Confidence bins use one fixed deterministic rule, so boundary values never
move between bins due to reduction order.

The module only uses the Python standard library and supports Python 3.10+.
"""

from __future__ import annotations

import json
import math
import operator
from dataclasses import dataclass, fields
from typing import Any, Dict, Iterable, Optional, Sequence, Tuple, Union

__version__ = "1.0.0"

__all__ = [
    "__version__",
    "EvalError",
    "ExactSum",
    "SampleFeatures",
    "BinReport",
    "EvalResult",
    "StreamingMulticlassEvaluator",
    "MulticlassEvalAccumulator",
    "StreamingMulticlassMetrics",
    "StreamingECE",
    "OnlineMulticlassEvaluator",
    "sample_features",
    "stable_cross_entropy",
    "bin_index",
    "evaluate",
    "cross_entropy",
    "expected_calibration_error",
    "compute_ece",
    "calculate_ece",
    "weighted_accuracy",
    "compute_cross_entropy",
    "merge_evaluators",
    "MulticlassEvaluator",
    "StreamEvaluator",
]

Number = Union[int, float]
Probs = Sequence[Number]

STATE_FORMAT = "streaming-multiclass-eval/1"


class EvalError(ValueError):
    """Raised when an input or merge operation violates the module contract."""


def _is_scalar_number(value: Any) -> bool:
    # bool is a subclass of int and is accepted as a broadcast weight (True == 1).
    return isinstance(value, (int, float))


def _json_safe(value: Any) -> Any:
    """Convert non-finite floats to ``None`` so ``json.dumps`` emits strict JSON."""
    if isinstance(value, float) and not math.isfinite(value):
        return None
    return value


def _rat_to_float(numerator: int, exponent: int) -> float:
    """Return the correctly rounded float of ``numerator / 2**exponent``."""
    if numerator == 0:
        return 0.0
    try:
        return numerator / (1 << exponent)
    except OverflowError:
        return math.copysign(math.inf, -1.0 if numerator < 0 else 1.0)


def pair_ratio(n1: int, e1: int, n2: int, e2: int) -> float:
    """Correctly rounded value of ``(n1 / 2**e1) / (n2 / 2**e2)``."""
    if n2 == 0:
        raise EvalError("cannot compute ratio with zero denominator")
    numerator = n1 << e2
    denominator = n2 << e1
    try:
        return numerator / denominator
    except OverflowError:
        return math.copysign(math.inf, -1.0 if (n1 < 0) != (n2 < 0) else 1.0)


def combine_pairs(pairs: Iterable[Tuple[int, int]]) -> Tuple[int, int]:
    """Exact sum of rational pairs ``(numerator, 2**-exponent)``."""
    numerator = 0
    exponent = 0
    for item_n, item_e in pairs:
        if item_e > exponent:
            numerator <<= item_e - exponent
            exponent = item_e
        numerator += item_n << (exponent - item_e)
    return numerator, exponent


class ExactSum:
    """Order-independent exact sum of finite IEEE-754 floats.

    The total is kept as an exact rational ``_num / 2**_exp``. Every leaf is
    converted with :meth:`float.as_integer_ratio` and added with arbitrary
    precision integers, so wide weight ranges (ten+ orders of magnitude) and
    arbitrary addition order cannot lose small contributions or change the
    result. Two accumulators merge exactly by aligning their denominators.

    Infinities and NaNs are recorded as flags instead of entering the rational
    sum, which keeps merge semantics deterministic.
    """

    __slots__ = ("_num", "_exp", "_pos_inf", "_neg_inf", "_nan")

    def __init__(self, values: Optional[Iterable[Number]] = None) -> None:
        self._num = 0
        self._exp = 0
        self._pos_inf = 0
        self._neg_inf = 0
        self._nan = False
        if values is not None:
            for value in values:
                self.add(value)

    def add(self, value: Number) -> "ExactSum":
        try:
            x = float(value)
        except (TypeError, ValueError, OverflowError) as exc:
            raise EvalError(f"expected a real number, got {value!r}") from exc
        if math.isnan(x):
            self._nan = True
            return self
        if math.isinf(x):
            if x > 0.0:
                self._pos_inf += 1
            else:
                self._neg_inf += 1
            return self
        numerator, denominator = x.as_integer_ratio()
        leaf_exp = denominator.bit_length() - 1
        if leaf_exp > self._exp:
            self._num <<= leaf_exp - self._exp
            self._exp = leaf_exp
        self._num += numerator << (self._exp - leaf_exp)
        return self

    def merge(self, other: "ExactSum") -> "ExactSum":
        if not isinstance(other, ExactSum):
            raise TypeError("ExactSum.merge expects an ExactSum")
        self._nan = self._nan or other._nan
        self._pos_inf += other._pos_inf
        self._neg_inf += other._neg_inf
        if other._exp > self._exp:
            self._num <<= other._exp - self._exp
            self._exp = other._exp
        self._num += other._num << (self._exp - other._exp)
        return self

    @property
    def numerator(self) -> int:
        return self._num

    @property
    def exponent(self) -> int:
        return self._exp

    @property
    def has_positive_infinity(self) -> bool:
        return self._pos_inf > 0

    @property
    def has_negative_infinity(self) -> bool:
        return self._neg_inf > 0

    @property
    def has_nan(self) -> bool:
        return self._nan

    def as_float(self) -> float:
        """Correctly rounded float of the exact sum."""
        if self._nan:
            return math.nan
        if self._pos_inf and self._neg_inf:
            return math.nan
        if self._pos_inf:
            return math.inf
        if self._neg_inf:
            return -math.inf
        return _rat_to_float(self._num, self._exp)

    def to_state(self) -> Dict[str, Any]:
        return {
            "n": self._num,
            "e": self._exp,
            "ip": self._pos_inf,
            "in": self._neg_inf,
            "nan": self._nan,
        }

    @classmethod
    def from_state(cls, state: Dict[str, Any]) -> "ExactSum":
        accumulator = cls()
        accumulator._num = int(state.get("n", 0))
        accumulator._exp = int(state.get("e", 0))
        accumulator._pos_inf = int(state.get("ip", 0))
        accumulator._neg_inf = int(state.get("in", 0))
        accumulator._nan = bool(state.get("nan", False))
        return accumulator

    def __repr__(self) -> str:
        return (
            f"ExactSum(value={self.as_float()!r}, exact_bits=({self._num}, {self._exp}), "
            f"pos_inf={self._pos_inf}, neg_inf={self._neg_inf}, nan={self._nan})"
        )


def bin_index(confidence: float, num_bins: int) -> int:
    """Deterministic fixed-width bin id for a confidence in ``[0, 1]``.

    Convention: bin ``j`` covers ``[j / num_bins, (j + 1) / num_bins)`` and
    the final bin is closed at ``1``. The id is
    ``min(num_bins - 1, floor(confidence * num_bins))``. The rule is a pure
    function of the per-sample confidence float, so it is unaffected by
    batching, permutation or shard merging.
    """
    bins = operator.index(num_bins)
    if bins < 1:
        raise EvalError("num_bins must be >= 1")
    index = math.floor(float(confidence) * bins)
    if index < 0:
        return 0
    if index >= bins:
        return bins - 1
    return index


@dataclass(frozen=True)
class SampleFeatures:
    """Deterministic per-sample statistics."""

    cross_entropy: float
    confidence: float
    predicted: int
    label: int
    bin_id: int
    correct: bool


def sample_features(
    probs: Probs,
    label: int,
    num_bins: int = 15,
    num_classes: Optional[int] = None,
) -> SampleFeatures:
    """Compute CE, confidence, prediction and bin id for one sample.

    ``probs`` is a non-negative probability-like vector (it need not sum to
    one). It is normalized with a max-ratio stable procedure::

        m = max(v); r_k = v_k / m; R = sum(r_k); p_k = r_k / R

    Because every ratio is divided by the same maximum, multiplying the whole
    input vector by any positive constant cancels in ``r_k``. Cross-entropy is
    evaluated as ``log(R) - log(r_y)`` (with a guarded fallback that uses
    ``log(m) - log(v_y)`` if a ratio underflowed), avoiding ``log(0)`` except
    for a genuinely strict zero true-class probability, which yields ``inf``.
    """
    try:
        width = len(probs)
    except TypeError:
        probs = list(probs)
        width = len(probs)
    if width < 1:
        raise EvalError("probability vector must not be empty")
    expected = operator.index(num_classes) if num_classes is not None else width
    if width != expected:
        raise EvalError(f"expected {expected} probabilities, got {width}")
    label_index = operator.index(label)
    if not 0 <= label_index < width:
        raise EvalError(f"label {label_index} out of range [0, {width - 1}]")
    bins = operator.index(num_bins)
    if bins < 1:
        raise EvalError("num_bins must be >= 1")

    values = [float(value) for value in probs]
    for value in values:
        if math.isnan(value):
            raise EvalError("probability vector contains NaN")
        if value < 0.0:
            raise EvalError("probability values must be non-negative")

    infinite_positions = [index for index, value in enumerate(values) if math.isinf(value)]
    if infinite_positions:
        predicted = infinite_positions[0]
        inf_count = len(infinite_positions)
        confidence = 1.0 / inf_count
        if label_index in infinite_positions:
            cross_entropy = math.log(inf_count)
        else:
            cross_entropy = math.inf
        return SampleFeatures(
            cross_entropy=cross_entropy,
            confidence=confidence,
            predicted=predicted,
            label=label_index,
            bin_id=bin_index(confidence, bins),
            correct=predicted == label_index,
        )

    maximum = max(values)
    if maximum == 0.0:
        raise EvalError("probability vector is all zeros and cannot be normalized")

    predicted = 0
    for index in range(1, width):
        if values[index] > values[predicted]:
            predicted = index

    ratios = [value / maximum for value in values]
    ratio_sum = math.fsum(ratios)
    confidence = 1.0 / ratio_sum
    bin_id_value = bin_index(confidence, bins)

    true_value = values[label_index]
    if true_value == 0.0:
        cross_entropy = math.inf
    else:
        true_ratio = ratios[label_index]
        if true_ratio == 0.0:
            cross_entropy = math.log(ratio_sum) + math.log(maximum) - math.log(true_value)
        else:
            cross_entropy = math.log(ratio_sum) - math.log(true_ratio)

    return SampleFeatures(
        cross_entropy=cross_entropy,
        confidence=confidence,
        predicted=predicted,
        label=label_index,
        bin_id=bin_id_value,
        correct=predicted == label_index,
    )


def stable_cross_entropy(probs: Probs, label: int) -> float:
    """Stable per-sample cross-entropy of a probability-like vector."""
    return sample_features(probs, label, num_bins=1).cross_entropy


@dataclass
class BinReport:
    """Statistics for one confidence bin."""

    index: int
    lower_edge: float
    upper_edge: float
    sample_count: int
    correct_count: int
    weight: float
    weight_fraction: float
    accuracy: float
    confidence: float
    gap: float
    ece_contribution: float

    def to_dict(self) -> Dict[str, Any]:
        return {
            field.name: _json_safe(getattr(self, field.name))
            for field in fields(self)
        }


@dataclass
class EvalResult:
    """Finalized metrics of an evaluator."""

    num_samples: int
    num_classes: int
    num_bins: int
    cross_entropy: Optional[float]
    ece: Optional[float]
    accuracy: Optional[float]
    total_weight: float
    infinite_ce_samples: int
    infinite_ce_weight: float
    bins: Tuple[BinReport, ...] = ()

    def to_dict(self) -> Dict[str, Any]:
        result: Dict[str, Any] = {
            field.name: _json_safe(getattr(self, field.name))
            for field in fields(self)
            if field.name != "bins"
        }
        result["bins"] = [bin_report.to_dict() for bin_report in self.bins]
        return result


class _FlatRow:
    """Sequence adapter over a flat ``length == num_classes * rows`` buffer."""

    __slots__ = ("_data", "_start", "_length")

    def __init__(self, data: Sequence[Number], start: int, length: int) -> None:
        self._data = data
        self._start = start
        self._length = length

    def __len__(self) -> int:
        return self._length

    def __getitem__(self, index: int) -> Number:
        return self._data[self._start + index]


class StreamingMulticlassEvaluator:
    """Streaming, mergeable accumulator for weighted multiclass CE and ECE.

    Typical usage::

        evaluator = StreamingMulticlassEvaluator(num_classes=10, num_bins=15)
        for batch in shard_batches:
            evaluator.update_batch(prob_vectors, labels, weights)
        result = evaluator.result()

    Shards are merged with :meth:`merge` (or by merging serialized states via
    :meth:`to_state` / :meth:`from_state`). Merging evaluators fed with
    disjoint sample sets yields exactly the same state and metrics as one
    evaluator fed with all samples in any order.
    """

    def __init__(self, num_classes: int, num_bins: int = 15) -> None:
        classes = operator.index(num_classes)
        bins = operator.index(num_bins)
        if classes < 1:
            raise EvalError("num_classes must be >= 1")
        if bins < 1:
            raise EvalError("num_bins must be >= 1")
        self._num_classes = classes
        self._num_bins = bins
        self._count = 0
        self._zero_weight_count = 0
        self._infinite_ce_count = 0
        self._ce_sum = ExactSum()
        self._infinite_ce_weight = ExactSum()
        self._bin_count = [0] * bins
        self._bin_correct_count = [0] * bins
        self._bin_weight = [ExactSum() for _ in range(bins)]
        self._bin_correct_weight = [ExactSum() for _ in range(bins)]
        self._bin_conf_weight = [ExactSum() for _ in range(bins)]

    @property
    def num_classes(self) -> int:
        return self._num_classes

    @property
    def num_bins(self) -> int:
        return self._num_bins

    @property
    def num_samples(self) -> int:
        return self._count

    @property
    def zero_weight_count(self) -> int:
        return self._zero_weight_count

    @property
    def infinite_ce_samples(self) -> int:
        return self._infinite_ce_count

    @staticmethod
    def _coerce_weight(weight: Number) -> float:
        try:
            value = float(weight)
        except (TypeError, ValueError, OverflowError) as exc:
            raise EvalError(f"weight must be a real number, got {weight!r}") from exc
        if math.isnan(value) or math.isinf(value) or value < 0.0:
            raise EvalError("weights must be finite and non-negative")
        return value

    def update_one(self, probs: Probs, label: int, weight: Number = 1.0) -> "StreamingMulticlassEvaluator":
        """Add one weighted sample."""
        weight_value = self._coerce_weight(weight)
        features = sample_features(
            probs,
            label,
            num_bins=self._num_bins,
            num_classes=self._num_classes,
        )
        self._count += 1
        bin_id = features.bin_id
        self._bin_count[bin_id] += 1
        if features.correct:
            self._bin_correct_count[bin_id] += 1

        if weight_value == 0.0:
            self._zero_weight_count += 1
            return self

        self._bin_weight[bin_id].add(weight_value)
        self._bin_conf_weight[bin_id].add(weight_value * features.confidence)
        if features.correct:
            self._bin_correct_weight[bin_id].add(weight_value)

        if math.isinf(features.cross_entropy):
            self._infinite_ce_count += 1
            self._infinite_ce_weight.add(weight_value)
            self._ce_sum.add(math.inf)
        else:
            self._ce_sum.add(weight_value * features.cross_entropy)
        return self

    def update_batch(
        self,
        probs_batch: Iterable[Probs],
        labels: Sequence[int],
        weights: Optional[Union[Number, Sequence[Number]]] = None,
    ) -> "StreamingMulticlassEvaluator":
        """Add a batch of samples.

        ``weights`` may be omitted (all ones), a scalar broadcast to every
        sample, or a sequence with one weight per sample.
        """
        try:
            row_count = len(probs_batch)  # type: ignore[arg-type]
        except TypeError:
            row_count = None
        try:
            label_count = len(labels)
        except TypeError as exc:
            raise EvalError("labels must be a sized sequence") from exc
        if row_count is not None and row_count != label_count:
            raise EvalError(
                f"probs_batch has {row_count} rows but labels has {label_count}"
            )

        scalar_weight = _is_scalar_number(weights) if weights is not None else False
        if weights is not None and not scalar_weight:
            try:
                weight_count = len(weights)  # type: ignore[arg-type]
            except TypeError as exc:
                raise EvalError("weights must be a scalar or a sized sequence") from exc
            if weight_count != label_count:
                raise EvalError(
                    f"weights has {weight_count} entries but labels has {label_count}"
                )

        if weights is None:
            for probs, label in zip(probs_batch, labels):
                self.update_one(probs, label, 1.0)
        elif scalar_weight:
            broadcast = self._coerce_weight(weights)
            for probs, label in zip(probs_batch, labels):
                self.update_one(probs, label, broadcast)
        else:
            for probs, label, weight in zip(probs_batch, labels, weights):  # type: ignore[call-overload]
                self.update_one(probs, label, weight)
        return self

    def update_records(
        self, records: Iterable[Union[Tuple[Probs, int], Tuple[Probs, int, Number]]]
    ) -> "StreamingMulticlassEvaluator":
        """Add records shaped as ``(probs, label)`` or ``(probs, label, weight)``."""
        for record in records:
            try:
                record_length = len(record)
            except TypeError as exc:
                raise EvalError("each record must be a tuple/list") from exc
            if record_length == 2:
                probs, label = record
                self.update_one(probs, label, 1.0)
            elif record_length == 3:
                probs, label, weight = record
                self.update_one(probs, label, weight)
            else:
                raise EvalError("record must be (probs, label) or (probs, label, weight)")
        return self

    def update_flat(
        self,
        flat_probs: Sequence[Number],
        labels: Sequence[int],
        weights: Optional[Union[Number, Sequence[Number]]] = None,
    ) -> "StreamingMulticlassEvaluator":
        """Add rows stored as one flat sequence of length ``n * num_classes``."""
        try:
            sample_count = len(labels)
        except TypeError as exc:
            raise EvalError("labels must be a sized sequence") from exc
        try:
            flat_length = len(flat_probs)
        except TypeError as exc:
            raise EvalError("flat_probs must be a sized sequence") from exc
        expected_length = sample_count * self._num_classes
        if flat_length != expected_length:
            raise EvalError(
                f"flat_probs length {flat_length} != {sample_count} * {self._num_classes}"
            )
        scalar_weight = _is_scalar_number(weights) if weights is not None else False
        if weights is not None and not scalar_weight:
            if len(weights) != sample_count:  # type: ignore[arg-type]
                raise EvalError("weights length does not match labels")

        row = _FlatRow(flat_probs, 0, self._num_classes)
        for index, label in enumerate(labels):
            row._start = index * self._num_classes
            if weights is None:
                weight = 1.0
            elif scalar_weight:
                weight = weights
            else:
                weight = weights[index]  # type: ignore[index]
            self.update_one(row, label, weight)
        return self

    def merge(self, other: "StreamingMulticlassEvaluator") -> "StreamingMulticlassEvaluator":
        """Merge another evaluator's disjoint sample set into this one."""
        if not isinstance(other, StreamingMulticlassEvaluator):
            raise TypeError("merge expects a StreamingMulticlassEvaluator")
        if other._num_classes != self._num_classes or other._num_bins != self._num_bins:
            raise EvalError(
                "cannot merge evaluators with different num_classes/num_bins: "
                f"({other._num_classes}, {other._num_bins}) vs "
                f"({self._num_classes}, {self._num_bins})"
            )
        self._count += other._count
        self._zero_weight_count += other._zero_weight_count
        self._infinite_ce_count += other._infinite_ce_count
        self._ce_sum.merge(other._ce_sum)
        self._infinite_ce_weight.merge(other._infinite_ce_weight)
        for index in range(self._num_bins):
            self._bin_count[index] += other._bin_count[index]
            self._bin_correct_count[index] += other._bin_correct_count[index]
            self._bin_weight[index].merge(other._bin_weight[index])
            self._bin_correct_weight[index].merge(other._bin_correct_weight[index])
            self._bin_conf_weight[index].merge(other._bin_conf_weight[index])
        return self

    def clone(self) -> "StreamingMulticlassEvaluator":
        return StreamingMulticlassEvaluator.from_state(self.to_state())

    def __add__(self, other: "StreamingMulticlassEvaluator") -> "StreamingMulticlassEvaluator":
        merged = self.clone()
        return merged.merge(other)

    def __iadd__(self, other: "StreamingMulticlassEvaluator") -> "StreamingMulticlassEvaluator":
        return self.merge(other)

    @classmethod
    def merge_all(
        cls, evaluators: Iterable["StreamingMulticlassEvaluator"]
    ) -> "StreamingMulticlassEvaluator":
        """Merge a non-empty iterable of evaluators into a new one."""
        evaluator_list = list(evaluators)
        if not evaluator_list:
            raise EvalError("merge_all requires at least one evaluator")
        merged = evaluator_list[0].clone()
        for evaluator in evaluator_list[1:]:
            merged.merge(evaluator)
        return merged

    def _total_weight_pair(self) -> Tuple[int, int]:
        return combine_pairs(
            (summator.numerator, summator.exponent) for summator in self._bin_weight
        )

    def bin_reports(self) -> Tuple[BinReport, ...]:
        """Per-bin weighted accuracy, confidence, gap and ECE contribution."""
        total_n, total_e = self._total_weight_pair()
        reports = []
        for index in range(self._num_bins):
            weight_sum = self._bin_weight[index]
            correct_sum = self._bin_correct_weight[index]
            confidence_sum = self._bin_conf_weight[index]
            lower_edge = index / self._num_bins
            upper_edge = (index + 1) / self._num_bins
            base = BinReport(
                index=index,
                lower_edge=lower_edge,
                upper_edge=upper_edge,
                sample_count=self._bin_count[index],
                correct_count=self._bin_correct_count[index],
                weight=weight_sum.as_float(),
                weight_fraction=math.nan,
                accuracy=math.nan,
                confidence=math.nan,
                gap=math.nan,
                ece_contribution=0.0,
            )
            if weight_sum.numerator == 0:
                reports.append(base)
                continue
            accuracy = pair_ratio(
                correct_sum.numerator,
                correct_sum.exponent,
                weight_sum.numerator,
                weight_sum.exponent,
            )
            confidence = pair_ratio(
                confidence_sum.numerator,
                confidence_sum.exponent,
                weight_sum.numerator,
                weight_sum.exponent,
            )
            weight_fraction = pair_ratio(
                weight_sum.numerator,
                weight_sum.exponent,
                total_n,
                total_e,
            )
            gap = abs(accuracy - confidence)
            reports.append(
                BinReport(
                    index=index,
                    lower_edge=lower_edge,
                    upper_edge=upper_edge,
                    sample_count=self._bin_count[index],
                    correct_count=self._bin_correct_count[index],
                    weight=weight_sum.as_float(),
                    weight_fraction=weight_fraction,
                    accuracy=accuracy,
                    confidence=confidence,
                    gap=gap,
                    ece_contribution=weight_fraction * gap,
                )
            )
        return tuple(reports)

    def result(self) -> EvalResult:
        """Compute the finalized metrics.

        The returned floats are deterministic functions of the exact rational
        state, so repeated finalization and merged-vs-single scans agree
        bitwise.
        """
        total_n, total_e = self._total_weight_pair()
        total_weight = _rat_to_float(total_n, total_e)
        reports = self.bin_reports()

        if total_n == 0:
            return EvalResult(
                num_samples=self._count,
                num_classes=self._num_classes,
                num_bins=self._num_bins,
                cross_entropy=math.nan,
                ece=math.nan,
                accuracy=math.nan,
                total_weight=0.0,
                infinite_ce_samples=self._infinite_ce_count,
                infinite_ce_weight=self._infinite_ce_weight.as_float(),
                bins=reports,
            )

        if self._ce_sum.has_nan:
            cross_entropy: Optional[float] = math.nan
        elif self._ce_sum.has_positive_infinity or self._ce_sum.has_negative_infinity:
            cross_entropy = math.inf if self._ce_sum.has_positive_infinity else -math.inf
        else:
            cross_entropy = pair_ratio(
                self._ce_sum.numerator,
                self._ce_sum.exponent,
                total_n,
                total_e,
            )

        correct_n, correct_e = combine_pairs(
            (summator.numerator, summator.exponent)
            for summator in self._bin_correct_weight
        )
        accuracy = pair_ratio(correct_n, correct_e, total_n, total_e)
        ece = math.fsum(
            report.ece_contribution for report in reports if not math.isnan(report.gap)
        )
        if ece < 0.0:
            ece = 0.0
        elif ece > 1.0:
            ece = 1.0
        if ece == 0.0:
            ece = 0.0

        return EvalResult(
            num_samples=self._count,
            num_classes=self._num_classes,
            num_bins=self._num_bins,
            cross_entropy=cross_entropy,
            ece=ece,
            accuracy=accuracy,
            total_weight=total_weight,
            infinite_ce_samples=self._infinite_ce_count,
            infinite_ce_weight=self._infinite_ce_weight.as_float(),
            bins=reports,
        )

    def metrics(self) -> Dict[str, Any]:
        """JSON-safe dictionary of :meth:`result`."""
        return self.result().to_dict()

    def to_state(self) -> Dict[str, Any]:
        """Serialize the full mergeable state to a JSON-safe dictionary."""
        return {
            "format": STATE_FORMAT,
            "num_classes": self._num_classes,
            "num_bins": self._num_bins,
            "count": self._count,
            "zero_weight_count": self._zero_weight_count,
            "infinite_ce_count": self._infinite_ce_count,
            "ce_sum": self._ce_sum.to_state(),
            "infinite_ce_weight": self._infinite_ce_weight.to_state(),
            "bins": [
                {
                    "count": self._bin_count[index],
                    "correct_count": self._bin_correct_count[index],
                    "weight": self._bin_weight[index].to_state(),
                    "correct_weight": self._bin_correct_weight[index].to_state(),
                    "conf_weight": self._bin_conf_weight[index].to_state(),
                }
                for index in range(self._num_bins)
            ],
        }

    @classmethod
    def from_state(cls, state: Dict[str, Any]) -> "StreamingMulticlassEvaluator":
        """Rebuild an evaluator from :meth:`to_state` output."""
        if not isinstance(state, dict):
            raise EvalError("state must be a dictionary")
        num_classes = int(state["num_classes"])
        num_bins = int(state["num_bins"])
        evaluator = cls(num_classes, num_bins)
        evaluator._count = int(state.get("count", 0))
        evaluator._zero_weight_count = int(state.get("zero_weight_count", 0))
        evaluator._infinite_ce_count = int(state.get("infinite_ce_count", 0))
        evaluator._ce_sum = ExactSum.from_state(state.get("ce_sum", {}))
        evaluator._infinite_ce_weight = ExactSum.from_state(
            state.get("infinite_ce_weight", {})
        )
        bin_states = state.get("bins", [])
        if len(bin_states) != num_bins:
            raise EvalError(
                f"state has {len(bin_states)} bins, expected {num_bins}"
            )
        for index, bin_state in enumerate(bin_states):
            evaluator._bin_count[index] = int(bin_state.get("count", 0))
            evaluator._bin_correct_count[index] = int(bin_state.get("correct_count", 0))
            evaluator._bin_weight[index] = ExactSum.from_state(bin_state.get("weight", {}))
            evaluator._bin_correct_weight[index] = ExactSum.from_state(
                bin_state.get("correct_weight", {})
            )
            evaluator._bin_conf_weight[index] = ExactSum.from_state(
                bin_state.get("conf_weight", {})
            )
        return evaluator

    def to_json(self, indent: Optional[int] = None) -> str:
        return json.dumps(self.to_state(), ensure_ascii=False, indent=indent)

    @classmethod
    def from_json(cls, text: str) -> "StreamingMulticlassEvaluator":
        return cls.from_state(json.loads(text))

    def __repr__(self) -> str:
        result = self.result()
        return (
            f"StreamingMulticlassEvaluator(num_classes={self._num_classes}, "
            f"num_bins={self._num_bins}, samples={self._count}, "
            f"ce={result.cross_entropy!r}, ece={result.ece!r})"
        )


MulticlassEvalAccumulator = StreamingMulticlassEvaluator
StreamingMulticlassMetrics = StreamingMulticlassEvaluator
StreamingECE = StreamingMulticlassEvaluator
OnlineMulticlassEvaluator = StreamingMulticlassEvaluator
MulticlassEvaluator = StreamingMulticlassEvaluator
StreamEvaluator = StreamingMulticlassEvaluator


def evaluate(
    probs_batch: Iterable[Probs],
    labels: Sequence[int],
    weights: Optional[Union[Number, Sequence[Number]]] = None,
    num_classes: Optional[int] = None,
    num_bins: int = 15,
) -> EvalResult:
    """One-shot full scan: build an evaluator, update, and return the result."""
    if num_classes is None:
        try:
            first_row = probs_batch[0]  # type: ignore[index]
            num_classes = len(first_row)
        except (TypeError, IndexError) as exc:
            raise EvalError(
                "num_classes is required when probs_batch is not a sized sequence"
            ) from exc
    evaluator = StreamingMulticlassEvaluator(num_classes, num_bins)
    evaluator.update_batch(probs_batch, labels, weights)
    return evaluator.result()


def cross_entropy(
    probs_batch: Iterable[Probs],
    labels: Sequence[int],
    weights: Optional[Union[Number, Sequence[Number]]] = None,
    num_classes: Optional[int] = None,
    num_bins: int = 15,
) -> Optional[float]:
    """Weighted mean cross-entropy of a full batch."""
    return evaluate(probs_batch, labels, weights, num_classes, num_bins).cross_entropy


def expected_calibration_error(
    probs_batch: Iterable[Probs],
    labels: Sequence[int],
    weights: Optional[Union[Number, Sequence[Number]]] = None,
    num_classes: Optional[int] = None,
    num_bins: int = 15,
) -> Optional[float]:
    """Weighted ECE of a full batch."""
    return evaluate(probs_batch, labels, weights, num_classes, num_bins).ece


def weighted_accuracy(
    probs_batch: Iterable[Probs],
    labels: Sequence[int],
    weights: Optional[Union[Number, Sequence[Number]]] = None,
    num_classes: Optional[int] = None,
    num_bins: int = 15,
) -> Optional[float]:
    """Weighted argmax accuracy of a full batch."""
    return evaluate(probs_batch, labels, weights, num_classes, num_bins).accuracy


def merge_evaluators(
    evaluators: Iterable[StreamingMulticlassEvaluator],
) -> StreamingMulticlassEvaluator:
    """Merge multiple evaluators into a new evaluator."""
    return StreamingMulticlassEvaluator.merge_all(evaluators)


compute_cross_entropy = cross_entropy
compute_ece = expected_calibration_error
calculate_ece = expected_calibration_error


if __name__ == "__main__":
    demo_probs = [
        [0.70, 0.20, 0.10],
        [0.05, 0.90, 0.05],
        [0.01, 0.01, 0.98],
        [1.00, 0.00, 0.00],
    ]
    demo_labels = [0, 1, 2, 0]
    demo_weights = [1.0, 2.5, 10.0, 0.25]
    demo_result = evaluate(demo_probs, demo_labels, demo_weights, num_classes=3, num_bins=5)
    print(json.dumps(demo_result.to_dict(), ensure_ascii=False, indent=2))
