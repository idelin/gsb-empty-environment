"""Exact streaming weighted median and median absolute deviation (MAD).

The module uses only the Python standard library.  A
:class:`StreamingRobustMAD` accumulator keeps all distinct observed values
together with their aggregated, non-negative weights.  That retained order
information is what makes incremental updates and arbitrary shard merges
produce exactly the same result as one full-batch calculation.

All numeric ordering and quantile arithmetic is performed with
:class:`fractions.Fraction`.  This avoids cancellation when a stream is
translated by a very large constant or scaled by a very large positive factor.

The default weighted median is the first sorted value whose cumulative weight
is at least one half of the total weight.  MAD is the weighted median of
``abs(value - weighted_median)`` using the original sample weights.
"""

from __future__ import annotations

import json
import math
from dataclasses import dataclass
from decimal import Decimal
from fractions import Fraction
from numbers import Real
from typing import Any, Iterable, Iterator, Mapping, Sequence

__all__ = [
    "NORMAL_MAD_CONSISTENCY_FACTOR",
    "RobustEstimate",
    "StreamingRobustMAD",
    "StreamingMAD",
    "WeightedRobustMAD",
    "WeightedMAD",
    "WeightedRobustStatistics",
    "RobustMAD",
    "merge_streams",
    "median",
    "mad",
    "weighted_mad",
    "weighted_median",
]

NORMAL_MAD_CONSISTENCY_FACTOR = Fraction("1.4826")

NumberLike = Any
Group = tuple[Fraction, Fraction]


def _to_fraction(value: NumberLike, field_name: str = "value") -> Fraction:
    """Convert supported numeric inputs to an exact rational."""
    if isinstance(value, Fraction):
        return value
    if isinstance(value, bool):
        return Fraction(int(value))
    if isinstance(value, int):
        return Fraction(value)
    if isinstance(value, float):
        if not math.isfinite(value):
            raise ValueError(f"{field_name} must be finite; got {value!r}")
        return Fraction(value)
    if isinstance(value, Decimal):
        if not value.is_finite():
            raise ValueError(f"{field_name} must be finite; got {value!r}")
        return Fraction(value)
    if isinstance(value, str):
        text = value.strip()
        if not text:
            raise ValueError(f"{field_name} must be a non-empty numeric string")
        try:
            return Fraction(text)
        except (ValueError, ZeroDivisionError) as exc:
            raise ValueError(f"{field_name} is not a valid number: {value!r}") from exc
    try:
        return Fraction(value)
    except (TypeError, ValueError, OverflowError) as exc:
        raise TypeError(
            f"{field_name} must be a real number, got {type(value).__name__}: {value!r}"
        ) from exc


def _to_weight(value: NumberLike) -> Fraction:
    weight = _to_fraction(value, "weight")
    if weight < 0:
        raise ValueError(f"weights must be non-negative; got {value!r}")
    return weight


def _validate_rule(rule: str) -> str:
    if rule not in ("lower", "upper"):
        raise ValueError("median_rule must be 'lower' or 'upper'")
    return rule


def _pair_iter(
    values: Iterable[NumberLike],
    weights: NumberLike | Iterable[NumberLike] | None,
) -> Iterator[tuple[Fraction, Fraction]]:
    """Yield exact ``(value, weight)`` pairs from the flexible update forms."""
    if weights is None:
        items = list(values)
        if items and isinstance(items[0], (tuple, list)) and len(items[0]) == 2:
            for pair in items:
                if not isinstance(pair, (tuple, list)) or len(pair) != 2:
                    raise ValueError("pair samples must contain exactly (value, weight)")
                raw_value, raw_weight = pair
                yield _to_fraction(raw_value), _to_weight(raw_weight)
            return

        for raw_value in items:
            yield _to_fraction(raw_value), Fraction(1)
        return

    if isinstance(weights, (int, float, Fraction, Decimal, str)) or isinstance(weights, Real):
        weight = _to_weight(weights)
        for raw_value in values:
            yield _to_fraction(raw_value), weight
        return

    value_list = list(values)
    weight_list = list(weights)  # type: ignore[arg-type]
    if len(value_list) != len(weight_list):
        raise ValueError(
            f"values and weights must have the same length: "
            f"{len(value_list)} values vs {len(weight_list)} weights"
        )
    for raw_value, raw_weight in zip(value_list, weight_list):
        yield _to_fraction(raw_value), _to_weight(raw_weight)


def _aggregate_pairs(pairs: Iterable[tuple[Fraction, Fraction]]) -> list[Group]:
    """Sort pairs and combine equal values by summing their weights."""
    ordered = sorted(pairs, key=lambda pair: pair[0])
    groups: list[Group] = []
    for value, weight in ordered:
        if weight == 0:
            continue
        if groups and groups[-1][0] == value:
            groups[-1] = (value, groups[-1][1] + weight)
        else:
            groups.append((value, weight))
    return groups


def _merge_group_lists(left: Sequence[Group], right: Sequence[Group]) -> list[Group]:
    """Merge two sorted, uniquely grouped sequences."""
    merged: list[Group] = []
    i = 0
    j = 0
    while i < len(left) and j < len(right):
        left_value, left_weight = left[i]
        right_value, right_weight = right[j]
        if left_value < right_value:
            merged.append((left_value, left_weight))
            i += 1
        elif left_value > right_value:
            merged.append((right_value, right_weight))
            j += 1
        else:
            merged.append((left_value, left_weight + right_weight))
            i += 1
            j += 1
    merged.extend(left[i:])
    merged.extend(right[j:])
    return merged


def _weighted_median_groups(
    groups: Sequence[Group],
    total_weight: Fraction,
    rule: str = "lower",
) -> Fraction:
    if not groups:
        raise ValueError("cannot compute median from an empty stream")
    if total_weight <= 0:
        raise ValueError("total weight must be positive to compute a weighted median")
    if rule not in ("lower", "upper"):
        raise ValueError("median_rule must be 'lower' or 'upper'")

    target = total_weight / 2
    cumulative = Fraction(0)
    if rule == "lower":
        for value, weight in groups:
            cumulative += weight
            if cumulative >= target:
                return value
    else:
        for value, weight in groups:
            cumulative += weight
            if cumulative > target:
                return value

    return groups[-1][0]


def weighted_median(
    values: Iterable[NumberLike],
    weights: Iterable[NumberLike] | NumberLike | None = None,
    *,
    rule: str = "lower",
) -> Fraction:
    """Return the exact weighted median of ``values`` and optional ``weights``.

    ``values`` may also be an iterable of ``(value, weight)`` pairs when
    ``weights`` is omitted.
    """
    groups = _aggregate_pairs(_pair_iter(values, weights))
    total_weight = sum((weight for _, weight in groups), Fraction(0))
    return _weighted_median_groups(groups, total_weight, rule)


def weighted_mad(
    values: Iterable[NumberLike],
    weights: Iterable[NumberLike] | NumberLike | None = None,
    *,
    median: NumberLike | None = None,
    scale: NumberLike = 1,
    rule: str = "lower",
) -> Fraction:
    """Return raw weighted MAD, optionally multiplied by ``scale``.

    When ``median`` is omitted it is computed from the same weighted samples.
    Passing an explicit median is mainly useful for callers that already have
    a trusted location estimate.
    """
    groups = _aggregate_pairs(_pair_iter(values, weights))
    total_weight = sum((weight for _, weight in groups), Fraction(0))
    center = _to_fraction(median, "median") if median is not None else (
        _weighted_median_groups(groups, total_weight, rule)
    )

    deviations: list[Group] = []
    for value, weight in groups:
        deviation = abs(value - center)
        deviations.append((deviation, weight))

    mad_raw = _weighted_median_groups(
        _aggregate_pairs(deviations),
        total_weight,
        rule,
    )
    return mad_raw * _to_fraction(scale, "scale")


@dataclass(frozen=True)
class RobustEstimate:
    """Immutable snapshot of one robust statistics calculation."""

    count: int
    total_weight: Fraction
    median: Fraction
    mad_raw: Fraction
    mad_scale: Fraction = Fraction(1)

    @property
    def mad(self) -> Fraction:
        """MAD after applying the configured consistency/scale factor."""
        return self.mad_raw * self.mad_scale

    @property
    def normalized_mad(self) -> Fraction:
        """MAD multiplied by the usual 1.4826 normal consistency factor."""
        return self.mad_raw * NORMAL_MAD_CONSISTENCY_FACTOR

    def to_float_dict(self) -> dict[str, float | int]:
        """Return a JSON-friendly dictionary with floating-point values."""
        return {
            "count": self.count,
            "total_weight": float(self.total_weight),
            "median": float(self.median),
            "mad_raw": float(self.mad_raw),
            "mad": float(self.mad),
            "normalized_mad": float(self.normalized_mad),
        }

    def to_state(self) -> dict[str, Any]:
        """Return an exact, JSON-serializable state representation."""
        return {
            "version": 1,
            "count": self.count,
            "total_weight": str(self.total_weight),
            "median": str(self.median),
            "mad_raw": str(self.mad_raw),
            "mad_scale": str(self.mad_scale),
        }


class StreamingRobustMAD:
    """Incremental weighted median/MAD accumulator with exact shard merge."""

    def __init__(
        self,
        values: Iterable[NumberLike] | None = None,
        weights: Iterable[NumberLike] | NumberLike | None = None,
        *,
        mad_scale: NumberLike = 1,
        median_rule: str = "lower",
    ) -> None:
        self._groups: list[Group] = []
        self._total_weight = Fraction(0)
        self._count = 0
        self._mad_scale = _to_fraction(mad_scale, "mad_scale")
        if self._mad_scale < 0:
            raise ValueError("mad_scale must be non-negative")
        self._median_rule = _validate_rule(median_rule)
        self._estimate_cache: RobustEstimate | None = None
        if values is not None:
            self.update(values, weights)

    @property
    def count(self) -> int:
        """Number of raw observations added (including zero-weight rows)."""
        return self._count

    @property
    def total_weight(self) -> Fraction:
        """Exact sum of accepted non-negative weights."""
        return self._total_weight

    @property
    def mad_scale(self) -> Fraction:
        return self._mad_scale

    @property
    def median_rule(self) -> str:
        return self._median_rule

    @property
    def groups(self) -> tuple[Group, ...]:
        """Read-only sorted grouped observations as exact rational pairs."""
        return tuple(self._groups)

    def add(self, value: NumberLike, weight: NumberLike = 1) -> StreamingRobustMAD:
        """Add one weighted observation and return ``self``."""
        value_fraction = _to_fraction(value)
        weight_fraction = _to_weight(weight)
        self._count += 1
        if weight_fraction == 0:
            self._invalidate()
            return self

        insertion = 0
        while insertion < len(self._groups) and self._groups[insertion][0] < value_fraction:
            insertion += 1

        if insertion < len(self._groups) and self._groups[insertion][0] == value_fraction:
            existing_value, existing_weight = self._groups[insertion]
            self._groups[insertion] = (
                existing_value,
                existing_weight + weight_fraction,
            )
        else:
            self._groups.insert(insertion, (value_fraction, weight_fraction))
        self._total_weight += weight_fraction
        self._invalidate()
        return self

    def update(
        self,
        values: Iterable[NumberLike],
        weights: Iterable[NumberLike] | NumberLike | None = None,
    ) -> StreamingRobustMAD:
        """Add a batch of values, optionally with one scalar or a weight sequence.

        If ``weights`` is omitted and ``values`` is an iterable of
        ``(value, weight)`` pairs, those pairs are consumed directly.
        """
        pairs = list(_pair_iter(values, weights))
        if not pairs:
            return self

        self._count += len(pairs)
        added_groups = _aggregate_pairs(pairs)
        added_weight = sum((weight for _, weight in added_groups), Fraction(0))
        if added_weight == 0:
            self._invalidate()
            return self

        self._groups = _merge_group_lists(self._groups, added_groups)
        self._total_weight += added_weight
        self._invalidate()
        return self

    def add_pairs(self, samples: Iterable[tuple[NumberLike, NumberLike]]) -> StreamingRobustMAD:
        """Add an iterable of explicit ``(value, weight)`` samples."""
        return self.update(samples, None)

    def _invalidate(self) -> None:
        self._estimate_cache = None

    def copy(self) -> StreamingRobustMAD:
        """Return an independent deep-ish copy of this accumulator."""
        clone = StreamingRobustMAD(
            mad_scale=self._mad_scale,
            median_rule=self._median_rule,
        )
        clone._groups = list(self._groups)
        clone._total_weight = self._total_weight
        clone._count = self._count
        return clone

    def merge_inplace(self, other: StreamingRobustMAD) -> StreamingRobustMAD:
        """Merge another accumulator's raw weighted groups into ``self``."""
        if not isinstance(other, StreamingRobustMAD):
            raise TypeError(
                "merge_inplace expects a StreamingRobustMAD instance; "
                "use merge_streams for iterables or states"
            )
        self._groups = _merge_group_lists(self._groups, other._groups)
        self._total_weight += other._total_weight
        self._count += other._count
        self._invalidate()
        return self

    def merge(self, other: StreamingRobustMAD) -> StreamingRobustMAD:
        """Return a new accumulator containing ``self`` and ``other``."""
        return self.copy().merge_inplace(other)

    def __or__(self, other: StreamingRobustMAD) -> StreamingRobustMAD:
        return self.merge(other)

    def __ior__(self, other: StreamingRobustMAD) -> StreamingRobustMAD:
        return self.merge_inplace(other)

    @classmethod
    def merge_all(cls, streams: Iterable[StreamingRobustMAD]) -> StreamingRobustMAD:
        """Merge any number of shard accumulators in any order."""
        result = cls()
        for stream in streams:
            result.merge_inplace(stream)
        return result

    def calculate(self) -> RobustEstimate:
        """Compute and cache the exact median and raw MAD snapshot."""
        if self._estimate_cache is not None:
            return self._estimate_cache
        if not self._groups:
            raise ValueError("cannot calculate statistics from an empty stream")

        median_value = _weighted_median_groups(
            self._groups,
            self._total_weight,
            self._median_rule,
        )
        deviation_groups: list[Group] = []
        for value, weight in self._groups:
            deviation = abs(value - median_value)
            deviation_groups.append((deviation, weight))

        mad_raw = _weighted_median_groups(
            _aggregate_pairs(deviation_groups),
            self._total_weight,
            self._median_rule,
        )

        estimate = RobustEstimate(
            count=self._count,
            total_weight=self._total_weight,
            median=median_value,
            mad_raw=mad_raw,
            mad_scale=self._mad_scale,
        )
        self._estimate_cache = estimate
        return estimate

    @property
    def median(self) -> Fraction:
        """Exact weighted median."""
        return self.calculate().median

    @property
    def mad_raw(self) -> Fraction:
        """Exact weighted MAD before ``mad_scale`` is applied."""
        return self.calculate().mad_raw

    @property
    def mad(self) -> Fraction:
        """Exact weighted MAD after the configured ``mad_scale``."""
        return self.calculate().mad

    @property
    def normalized_mad(self) -> Fraction:
        """Raw MAD multiplied by the conventional 1.4826 factor."""
        return self.calculate().normalized_mad

    def median_float(self) -> float:
        """Return the median converted to a binary float."""
        return float(self.median)

    def mad_float(self) -> float:
        """Return the scaled MAD converted to a binary float."""
        return float(self.mad)

    def normalized_mad_float(self) -> float:
        """Return the 1.4826-normalized MAD converted to a binary float."""
        return float(self.normalized_mad)

    def to_state(self) -> dict[str, Any]:
        """Serialize exact grouped data and configuration to a plain dict."""
        return {
            "version": 1,
            "count": self._count,
            "total_weight": str(self._total_weight),
            "mad_scale": str(self._mad_scale),
            "median_rule": self._median_rule,
            "groups": [[str(value), str(weight)] for value, weight in self._groups],
        }

    def to_json(self) -> str:
        """Serialize exact state as JSON (rational values are strings)."""
        return json.dumps(self.to_state(), ensure_ascii=False, separators=(",", ":"))

    @classmethod
    def from_state(cls, state: Mapping[str, Any]) -> StreamingRobustMAD:
        """Restore an accumulator created by :meth:`to_state`."""
        if not isinstance(state, Mapping):
            raise TypeError("state must be a mapping")
        version = state.get("version", 1)
        if version != 1:
            raise ValueError(f"unsupported state version: {version!r}")

        rule = state.get("median_rule", "lower")
        scale = state.get("mad_scale", 1)
        stream = cls(mad_scale=scale, median_rule=rule)
        groups: list[Group] = []
        total_weight = Fraction(0)
        for raw_group in state.get("groups", []):
            if not isinstance(raw_group, (list, tuple)) or len(raw_group) != 2:
                raise ValueError("each state group must be [value, weight]")
            value = _to_fraction(raw_group[0], "group value")
            weight = _to_weight(raw_group[1])
            if weight:
                groups.append((value, weight))
                total_weight += weight
        stream._groups = _merge_group_lists([], _aggregate_pairs(groups))
        stream._total_weight = total_weight
        stream._count = int(state.get("count", sum(1 for _ in state.get("groups", []))))
        stream._invalidate()
        return stream

    @classmethod
    def from_json(cls, text: str) -> StreamingRobustMAD:
        """Restore an accumulator from :meth:`to_json` output."""
        return cls.from_state(json.loads(text))

    def __len__(self) -> int:
        return self._count

    def __repr__(self) -> str:
        estimate = None
        if self._groups and self._total_weight > 0:
            try:
                result = self.calculate()
                estimate = f" median={result.median!r}, mad={result.mad!r}"
            except ValueError:
                estimate = ""
        return (
            f"{type(self).__name__}(count={self._count}, "
            f"groups={len(self._groups)}, total_weight={self._total_weight!r}{estimate})"
        )


WeightedRobustMAD = StreamingRobustMAD
WeightedRobustStatistics = StreamingRobustMAD
StreamingMAD = StreamingRobustMAD
WeightedMAD = StreamingRobustMAD
RobustMAD = StreamingRobustMAD

median = weighted_median
mad = weighted_mad


def merge_streams(streams: Iterable[StreamingRobustMAD]) -> StreamingRobustMAD:
    """Merge an iterable of shard accumulators into one new accumulator."""
    return StreamingRobustMAD.merge_all(streams)


def robust_statistics(
    values: Iterable[NumberLike],
    weights: Iterable[NumberLike] | NumberLike | None = None,
    *,
    mad_scale: NumberLike = 1,
    median_rule: str = "lower",
) -> RobustEstimate:
    """Convenience one-shot calculation returning a :class:`RobustEstimate`."""
    return StreamingRobustMAD(
        values,
        weights,
        mad_scale=mad_scale,
        median_rule=median_rule,
    ).calculate()
