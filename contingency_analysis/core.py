"""Sparse multi-way contingency-table analysis.

The module is intentionally dependency-free and uses only the Python
standard library.  A table is represented by a dictionary of non-zero
frequency cells, so both memory use and analysis work are proportional to
the number of non-zero cells rather than the product of the marginal level
counts.

The likelihood-ratio statistic is the usual G-test statistic

    G2 = 2 * sum(O * log(O / E))

where ``O`` is an observed frequency and ``E`` is the expected frequency
under complete independence.  Before ``G2`` is evaluated, levels whose
one-dimensional marginal is zero are removed.  This makes zero expected
frequencies impossible and gives the exact degrees of freedom

    prod(active_levels[axis] - 1).

The normalized association effect is Cramer's V computed from ``G2`` for
two-way tables.  The same bounded definition is used for higher dimensions;
the final value is explicitly clamped to ``[0, 1]`` to remove round-off
overshoot.
"""

from __future__ import annotations

import csv
import io
import json
import math
import operator
from dataclasses import dataclass
from enum import Enum
from typing import Any, Iterable, Iterator, Sequence


__all__ = [
    "AnalysisResult",
    "AnalysisStatus",
    "ContingencyTable",
    "MultiwayContingencyTable",
    "SparseContingencyTable",
    "SparseTable",
    "Table",
    "analyze",
    "analyze_contingency",
    "analyze_dense",
    "analyze_matrix",
    "analyze_table",
    "chi2_survival",
    "cramers_v",
    "export_statistics",
    "from_records",
    "likelihood_ratio_test",
    "merge_shards",
    "merge_tables",
    "normalized_effect",
]


_MISSING = object()


class AnalysisStatus(str, Enum):
    """Structured outcome of an analysis.

    ``DEGENERATE`` is a successful, but association-free, result: after
    zero-marginal stripping at least one axis has fewer than two levels.
    """

    OK = "ok"
    EMPTY = "empty"
    DEGENERATE = "degenerate"
    NEGATIVE_FREQUENCY = "negative_frequency"

    ALL_ZERO = "empty"
    SINGLE_LEVEL = "degenerate"
    INVALID_NEGATIVE_FREQUENCY = "negative_frequency"

    def __str__(self) -> str:
        return self.value


@dataclass(frozen=True, slots=True)
class AnalysisResult:
    """Immutable, JSON-exportable result of one contingency-table analysis."""

    status: AnalysisStatus
    statistic: float
    degrees_of_freedom: int
    effect_size: float
    p_value: float
    total: int
    nonzero_cells: int
    active_shape: tuple[int, ...]
    original_shape: tuple[int, ...]
    mutual_information: float = 0.0
    normalized_mutual_information: float = 0.0
    alpha: float = 0.05
    message: str = ""

    @property
    def status_value(self) -> str:
        return self.status.value

    @property
    def g2(self) -> float:
        return self.statistic

    @property
    def llr(self) -> float:
        return self.statistic

    @property
    def likelihood_ratio(self) -> float:
        return self.statistic

    @property
    def log_likelihood_ratio(self) -> float:
        return self.statistic

    @property
    def statistic_value(self) -> float:
        return self.statistic

    @property
    def chi_square(self) -> float:
        return self.statistic

    @property
    def llr_statistic(self) -> float:
        return self.statistic

    @property
    def df(self) -> int:
        return self.degrees_of_freedom

    @property
    def dof(self) -> int:
        return self.degrees_of_freedom

    @property
    def effect(self) -> float:
        return self.effect_size

    @property
    def normalized_effect(self) -> float:
        return self.effect_size

    @property
    def normalized_effect_size(self) -> float:
        return self.effect_size

    @property
    def cramers_v(self) -> float:
        return self.effect_size

    @property
    def pvalue(self) -> float:
        return self.p_value

    @property
    def p(self) -> float:
        return self.p_value

    @property
    def n(self) -> int:
        return self.total

    @property
    def total_frequency(self) -> int:
        return self.total

    @property
    def valid(self) -> bool:
        return self.status in (AnalysisStatus.OK, AnalysisStatus.DEGENERATE)

    @property
    def empty(self) -> bool:
        return self.status is AnalysisStatus.EMPTY

    @property
    def degenerate(self) -> bool:
        return self.status is AnalysisStatus.DEGENERATE

    @property
    def significant(self) -> bool:
        return (
            self.status is AnalysisStatus.OK
            and self.p_value < self.alpha
        )

    @property
    def is_significant(self) -> bool:
        return self.significant

    @property
    def independent(self) -> bool:
        """True when the fitted independence model has zero deviance."""

        return self.valid and self.statistic == 0.0

    @property
    def reject_independence(self) -> bool:
        return self.significant

    @property
    def independence_test(self) -> dict[str, Any]:
        return {
            "statistic": self.statistic,
            "degrees_of_freedom": self.degrees_of_freedom,
            "p_value": self.p_value,
            "alpha": self.alpha,
            "significant": self.significant,
            "reject_independence": self.reject_independence,
        }

    def to_dict(self) -> dict[str, Any]:
        """Return a stable, JSON-compatible representation."""

        return {
            "status": self.status.value,
            "statistic": self.statistic,
            "likelihood_ratio": self.statistic,
            "g2": self.statistic,
            "degrees_of_freedom": self.degrees_of_freedom,
            "effect_size": self.effect_size,
            "cramers_v": self.effect_size,
            "p_value": self.p_value,
            "significant": self.significant,
            "alpha": self.alpha,
            "total": self.total,
            "nonzero_cells": self.nonzero_cells,
            "active_shape": list(self.active_shape),
            "original_shape": list(self.original_shape),
            "mutual_information": self.mutual_information,
            "normalized_mutual_information": self.normalized_mutual_information,
            "message": self.message,
        }

    def to_json(self, *, indent: int | None = None) -> str:
        return json.dumps(
            self.to_dict(),
            ensure_ascii=False,
            allow_nan=False,
            sort_keys=True,
            indent=indent,
        )

    def to_csv(self) -> str:
        return _result_as_csv(self)

    def export(
        self,
        *,
        format: str = "json",
        path: str | None = None,
        indent: int | None = 2,
    ) -> str:
        return export_statistics(
            self,
            format=format,
            path=path,
            indent=indent,
            alpha=self.alpha,
        )


def _coerce_count(value: Any) -> int:
    if isinstance(value, bool):
        raise TypeError("frequency counts must be integers, not bool")
    try:
        return operator.index(value)
    except TypeError as exc:
        raise TypeError("frequency counts must be integers") from exc


def _level_key(value: Any) -> tuple[str, str, str]:
    """A deterministic ordering key for arbitrary hashable level values."""

    value_type = type(value)
    return (
        value_type.__module__,
        value_type.__qualname__,
        repr(value),
    )


def _coordinate_key(coord: tuple[Any, ...]) -> tuple[tuple[str, str, str], ...]:
    return tuple(_level_key(value) for value in coord)


def _is_coordinate_like(value: Any, ndim: int) -> bool:
    return isinstance(value, (tuple, list)) and len(value) == ndim


def _looks_like_count(value: Any) -> bool:
    if isinstance(value, bool):
        return False
    try:
        operator.index(value)
    except TypeError:
        return False
    return True


def _log_int(value: int) -> float:
    # math.log accepts arbitrary-size Python integers and avoids an
    # intermediate integer-to-double overflow for very large counts.
    return math.log(value)


def _safe_product(values: Iterable[int]) -> int:
    result = 1
    for value in values:
        result *= value
    return result


def _unpack_shards(
    shards: tuple[SparseContingencyTable, ...]
) -> tuple[SparseContingencyTable, ...]:
    if (
        len(shards) == 1
        and not isinstance(shards[0], SparseContingencyTable)
    ):
        candidate = shards[0]
        try:
            expanded = tuple(candidate)
        except TypeError:
            return shards
        return expanded
    return shards


class SparseContingencyTable:
    """A sparse, multi-way contingency table with mutable frequency cells.

    Parameters
    ----------
    ndim:
        Number of dimensions (at least one).
    labels:
        Optional sequence of per-axis level collections.  Declaring labels
        is useful when a dense source has entirely empty rows or columns:
        such zero-marginal levels are retained in ``original_shape`` and
        removed automatically during analysis.
    name:
        Optional human-readable table name.
    strict:
        When true, a negative frequency raises ``ValueError`` immediately.
        The default is to record a structured negative-frequency status.
    """

    __slots__ = (
        "ndim",
        "name",
        "strict",
        "_cells",
        "_levels",
        "_negative_records",
        "_negative_example",
    )

    def __init__(
        self,
        ndim: int = 2,
        *,
        labels: Sequence[Iterable[Any]] | None = None,
        name: str | None = None,
        strict: bool = False,
    ) -> None:
        if isinstance(ndim, bool):
            raise TypeError("ndim must be an integer")
        try:
            ndim = operator.index(ndim)
        except TypeError as exc:
            raise TypeError("ndim must be an integer") from exc
        if ndim < 1:
            raise ValueError("ndim must be at least 1")

        self.ndim = ndim
        self.name = name
        self.strict = bool(strict)
        self._cells: dict[tuple[Any, ...], int] = {}
        self._levels: list[set[Any]] = [set() for _ in range(ndim)]
        self._negative_records = 0
        self._negative_example: tuple[tuple[Any, ...], int] | None = None

        if labels is not None:
            if len(labels) != ndim:
                raise ValueError(
                    f"labels must contain exactly {ndim} axis sequences"
                )
            for axis, levels in enumerate(labels):
                for level in levels:
                    try:
                        hash(level)
                    except TypeError as exc:
                        raise TypeError(
                            f"level {level!r} on axis {axis} is not hashable"
                        ) from exc
                    self._levels[axis].add(level)

    # ------------------------------------------------------------------
    # Accumulation and table properties
    # ------------------------------------------------------------------
    def add(self, *args: Any, count: Any = _MISSING) -> SparseContingencyTable:
        """Accumulate one sparse cell.

        Accepted forms for a two-dimensional table are::

            table.add((row, column))
            table.add((row, column), count)
            table.add(row, column)
            table.add(row, column, count)
            table.add((row, column), count=count)

        For an N-dimensional table the corresponding forms are a coordinate
        tuple, N separate levels, or either form followed by a count.
        """

        coord, effective_count = self._parse_add_arguments(args, count)
        return self._add_normalized(coord, effective_count)

    def accumulate(
        self, coord: Sequence[Any], count: Any = 1
    ) -> SparseContingencyTable:
        """Accumulate a coordinate tuple (a convenience alias for ``add``)."""

        return self.add(coord, count)

    def _parse_add_arguments(
        self, args: tuple[Any, ...], count: Any
    ) -> tuple[tuple[Any, ...], Any]:
        keyword_count_given = count is not _MISSING
        effective_keyword_count = 1 if count is _MISSING else count

        if len(args) == 2 and _is_coordinate_like(args[0], self.ndim):
            if keyword_count_given:
                raise TypeError("count was given both positionally and by keyword")
            return tuple(args[0]), args[1]

        if len(args) == 1 and _is_coordinate_like(args[0], self.ndim):
            return tuple(args[0]), effective_keyword_count

        if len(args) == self.ndim:
            return tuple(args), effective_keyword_count

        if len(args) == self.ndim + 1:
            if keyword_count_given:
                raise TypeError("count was given both positionally and by keyword")
            return tuple(args[:-1]), args[-1]

        raise TypeError(
            f"expected a coordinate of length {self.ndim} and an optional count"
        )

    def _add_normalized(
        self, coord: tuple[Any, ...], count: Any
    ) -> SparseContingencyTable:
        if len(coord) != self.ndim:
            raise ValueError(
                f"coordinate has {len(coord)} levels; expected {self.ndim}"
            )
        for axis, level in enumerate(coord):
            try:
                hash(level)
            except TypeError as exc:
                raise TypeError(
                    f"level {level!r} on axis {axis} is not hashable"
                ) from exc

        frequency = _coerce_count(count)
        if frequency < 0:
            if self.strict:
                raise ValueError("frequency count must be non-negative")
            self._negative_records += 1
            if self._negative_example is None:
                self._negative_example = (coord, frequency)
            return self

        for axis, level in enumerate(coord):
            self._levels[axis].add(level)

        if frequency == 0:
            return self

        old = self._cells.get(coord, 0)
        new = old + frequency
        if new:
            self._cells[coord] = new
        else:
            self._cells.pop(coord, None)
        return self

    @property
    def cells(self) -> dict[tuple[Any, ...], int]:
        """The internal coordinate-to-frequency mapping (non-zero cells only)."""

        return self._cells

    @property
    def nonzero_cells(self) -> int:
        return len(self._cells)

    @property
    def nnz(self) -> int:
        return len(self._cells)

    @property
    def total(self) -> int:
        return sum(self._cells.values())

    @property
    def total_frequency(self) -> int:
        return self.total

    @property
    def dimensions(self) -> int:
        return self.ndim

    @property
    def n(self) -> int:
        return self.total

    @property
    def shape(self) -> tuple[int, ...]:
        """Shape including declared but empty levels."""

        return tuple(len(levels) for levels in self._levels)

    @property
    def negative_records(self) -> int:
        return self._negative_records

    @property
    def negative_example(self) -> tuple[tuple[Any, ...], int] | None:
        return self._negative_example

    def levels(self, axis: int) -> tuple[Any, ...]:
        self._check_axis(axis)
        return tuple(sorted(self._levels[axis], key=_level_key))

    def _check_axis(self, axis: int) -> None:
        if axis < 0:
            axis += self.ndim
        if axis < 0 or axis >= self.ndim:
            raise IndexError(f"axis {axis} is out of range")

    def count(self, coord: Sequence[Any]) -> int:
        coord_tuple = tuple(coord)
        if len(coord_tuple) != self.ndim:
            raise ValueError(
                f"coordinate has {len(coord_tuple)} levels; expected {self.ndim}"
            )
        return self._cells.get(coord_tuple, 0)

    def __len__(self) -> int:
        return len(self._cells)

    def __iter__(self) -> Iterator[tuple[Any, ...]]:
        return iter(self._cells)

    def items(self) -> Iterator[tuple[tuple[Any, ...], int]]:
        return iter(self._cells.items())

    def records(self) -> Iterator[tuple[tuple[Any, ...], int]]:
        """Yield non-zero cells in deterministic coordinate order."""

        for coord in sorted(self._cells, key=_coordinate_key):
            yield coord, self._cells[coord]

    # ------------------------------------------------------------------
    # Copying, merging, construction and export
    # ------------------------------------------------------------------
    def copy(self) -> SparseContingencyTable:
        clone = type(self)(
            self.ndim,
            labels=[tuple(levels) for levels in self._levels],
            name=self.name,
            strict=self.strict,
        )
        clone._cells = dict(self._cells)
        clone._negative_records = self._negative_records
        clone._negative_example = self._negative_example
        return clone

    def update(self, other: SparseContingencyTable) -> SparseContingencyTable:
        """Merge another shard into this table in place."""

        if not isinstance(other, SparseContingencyTable):
            raise TypeError("other must be a SparseContingencyTable")
        if self.ndim != other.ndim:
            raise ValueError(
                f"cannot merge tables with {self.ndim} and {other.ndim} dimensions"
            )

        for axis in range(self.ndim):
            self._levels[axis].update(other._levels[axis])

        if other._negative_records:
            self._negative_records += other._negative_records
            if self._negative_example is None:
                self._negative_example = other._negative_example

        for coord, frequency in other._cells.items():
            old = self._cells.get(coord, 0)
            self._cells[coord] = old + frequency
        return self

    def merge(
        self,
        *others: SparseContingencyTable,
        in_place: bool = False,
    ) -> SparseContingencyTable:
        """Merge one or more shards.

        By default a new table is returned and the operands are untouched.
        Pass ``in_place=True`` to mutate this table and return ``self``.
        """

        target = self if in_place else self.copy()
        for other in _unpack_shards(others):
            target.update(other)
        return target

    def __add__(self, other: SparseContingencyTable) -> SparseContingencyTable:
        return self.merge(other)

    def __iadd__(self, other: SparseContingencyTable) -> SparseContingencyTable:
        return self.update(other)

    @classmethod
    def from_records(
        cls,
        records: Iterable[Sequence[Any]],
        *,
        ndim: int | None = None,
        labels: Sequence[Iterable[Any]] | None = None,
        name: str | None = None,
        strict: bool = False,
    ) -> SparseContingencyTable:
        """Build a table from a streaming coordinate/frequency iterable.

        Each record may be ``(coord_tuple, count)``, ``(*levels, count)`` or
        just ``(*levels,)`` (in which case the count defaults to one).  The
        iterable is consumed lazily and never materialized as a dense table.
        """

        if ndim is None:
            iterator = iter(records)
            try:
                first = next(iterator)
            except StopIteration:
                raise ValueError("cannot infer ndim from an empty record stream")
            first = tuple(first)
            if len(first) == 1 and isinstance(first[0], (tuple, list)):
                inferred_ndim = len(first[0])
            elif (
                len(first) == 2
                and isinstance(first[0], (tuple, list))
            ):
                inferred_ndim = len(first[0])
            elif len(first) == 2:
                # Prefer the common two-dimensional coordinate-only record
                # ``(row, column)``.  A one-dimensional ``(level, count)``
                # stream is ambiguous and can be made explicit with ndim=1.
                inferred_ndim = 2
            elif len(first) >= 2:
                inferred_ndim = (
                    len(first) - 1
                    if _looks_like_count(first[-1])
                    else len(first)
                )
            else:
                raise ValueError("cannot infer ndim from the first record")

            table = cls(
                inferred_ndim,
                labels=labels,
                name=name,
                strict=strict,
            )
            table._add_record(first)
            for record in iterator:
                table._add_record(record)
            return table

        table = cls(ndim, labels=labels, name=name, strict=strict)
        for record in records:
            table._add_record(record)
        return table

    def _add_record(self, record: Sequence[Any]) -> None:
        record_tuple = tuple(record)
        if (
            len(record_tuple) == 2
            and _is_coordinate_like(record_tuple[0], self.ndim)
        ):
            coord = tuple(record_tuple[0])
            frequency = record_tuple[1]
        elif len(record_tuple) == self.ndim + 1:
            coord = record_tuple[:-1]
            frequency = record_tuple[-1]
        elif len(record_tuple) == self.ndim:
            coord = record_tuple
            frequency = 1
        else:
            raise ValueError(
                f"record {record_tuple!r} does not match ndim={self.ndim}"
            )
        self._add_normalized(coord, frequency)

    @classmethod
    def from_dense(
        cls,
        matrix: Sequence[Sequence[Any]],
        *,
        row_labels: Sequence[Any] | None = None,
        col_labels: Sequence[Any] | None = None,
        labels: Sequence[Sequence[Any]] | None = None,
        name: str | None = None,
        strict: bool = False,
    ) -> SparseContingencyTable:
        """Build a two-way table from a dense nested sequence.

        Empty rows and columns are registered through their labels and are
        stripped later by the analyzer.  For large sparse inputs, prefer
        :meth:`from_records`.
        """

        if labels is not None:
            if len(labels) != 2:
                raise ValueError("dense input requires two label sequences")
            row_labels, col_labels = labels

        table = cls(
            2,
            labels=[
                row_labels if row_labels is not None else (),
                col_labels if col_labels is not None else (),
            ],
            name=name,
            strict=strict,
        )
        if row_labels is None:
            table._levels[0].update(range(len(matrix)))
        inferred_columns = 0
        for row_index, row in enumerate(matrix):
            if len(row) > 0 and col_labels is None:
                inferred_columns = max(inferred_columns, len(row))
            for col_index, frequency in enumerate(row):
                row_level = (
                    row_labels[row_index]
                    if row_labels is not None
                    else row_index
                )
                col_level = (
                    col_labels[col_index]
                    if col_labels is not None
                    else col_index
                )
                table._add_normalized((row_level, col_level), frequency)
        if col_labels is None:
            table._levels[1].update(range(inferred_columns))
        return table

    @classmethod
    def from_matrix(
        cls,
        matrix: Sequence[Sequence[Any]],
        *,
        row_labels: Sequence[Any] | None = None,
        col_labels: Sequence[Any] | None = None,
        labels: Sequence[Sequence[Any]] | None = None,
        name: str | None = None,
        strict: bool = False,
    ) -> SparseContingencyTable:
        """Alias for :meth:`from_dense`."""

        return cls.from_dense(
            matrix,
            row_labels=row_labels,
            col_labels=col_labels,
            labels=labels,
            name=name,
            strict=strict,
        )

    def to_dense(self, *, fill: Any = 0) -> Any:
        """Materialize a dense nested list (use only for small tables)."""

        axis_levels = [self.levels(axis) for axis in range(self.ndim)]
        shape = tuple(len(levels) for levels in axis_levels)

        if any(size == 0 for size in shape):
            return []

        index_by_level = [
            {level: index for index, level in enumerate(levels)}
            for levels in axis_levels
        ]
        dense: Any = [fill] * _safe_product(shape)
        for coord, frequency in self._cells.items():
            flat_index = 0
            for axis, level in enumerate(coord):
                flat_index = flat_index * shape[axis] + index_by_level[axis][level]
            dense[flat_index] = frequency

        if self.ndim == 1:
            return dense

        def nest(values: list[Any], sizes: tuple[int, ...]) -> Any:
            if not sizes:
                return values[0]
            step = _safe_product(sizes[1:])
            return [
                nest(values[index * step : (index + 1) * step], sizes[1:])
                for index in range(sizes[0])
            ]

        return nest(dense, shape)

    def to_dict(self) -> dict[str, Any]:
        return {
            "ndim": self.ndim,
            "name": self.name,
            "levels": [list(self.levels(axis)) for axis in range(self.ndim)],
            "cells": [
                {"coord": list(coord), "count": frequency}
                for coord, frequency in self.records()
            ],
            "negative_records": self._negative_records,
        }

    def to_json(self, *, indent: int | None = None) -> str:
        return json.dumps(
            self.to_dict(),
            ensure_ascii=False,
            allow_nan=False,
            sort_keys=True,
            indent=indent,
            default=_json_default,
        )

    # ------------------------------------------------------------------
    # Analysis and statistics export
    # ------------------------------------------------------------------
    def analyze(self, *, alpha: float = 0.05) -> AnalysisResult:
        return analyze_table(self, alpha=alpha)

    @classmethod
    def from_stream(
        cls,
        records: Iterable[Sequence[Any]],
        *,
        ndim: int | None = None,
        labels: Sequence[Iterable[Any]] | None = None,
        name: str | None = None,
        strict: bool = False,
    ) -> SparseContingencyTable:
        """Alias for :meth:`from_records`, emphasizing streaming input."""

        return cls.from_records(
            records,
            ndim=ndim,
            labels=labels,
            name=name,
            strict=strict,
        )

    @classmethod
    def merge_shards(
        cls,
        *tables: SparseContingencyTable,
        in_place: bool = False,
    ) -> SparseContingencyTable:
        """Merge shards; see :func:`merge_tables`."""

        return merge_tables(*tables, in_place=in_place)

    def statistics(self, *, alpha: float = 0.05) -> AnalysisResult:
        return self.analyze(alpha=alpha)

    def export_statistics(
        self,
        *,
        format: str = "json",
        path: str | None = None,
        indent: int | None = 2,
        alpha: float = 0.05,
    ) -> str:
        return export_statistics(
            self,
            format=format,
            path=path,
            indent=indent,
            alpha=alpha,
        )

    def __repr__(self) -> str:
        name = f" name={self.name!r}" if self.name is not None else ""
        return (
            f"{type(self).__name__}(ndim={self.ndim}, "
            f"shape={self.shape}, nnz={self.nnz}, total={self.total}{name})"
        )


ContingencyTable = SparseContingencyTable
SparseTable = SparseContingencyTable
MultiwayContingencyTable = SparseContingencyTable
Table = SparseContingencyTable


def _json_default(value: Any) -> Any:
    if isinstance(value, tuple):
        return list(value)
    return repr(value)


def _gamma_q_continued_fraction(a: float, x: float) -> float:
    """Upper regularized incomplete gamma via Lentz's continued fraction."""

    fpmin = 1.0e-300
    eps = 1.0e-14
    max_iterations = 10000

    b = x + 1.0 - a
    c = 1.0 / fpmin
    d = 1.0 / b
    h = d
    for iteration in range(1, max_iterations + 1):
        an = -iteration * (iteration - a)
        b += 2.0
        d = an * d + b
        if abs(d) < fpmin:
            d = fpmin
        c = b + an / c
        if abs(c) < fpmin:
            c = fpmin
        d = 1.0 / d
        delta = d * c
        h *= delta
        if abs(delta - 1.0) < eps:
            break
    return h


def _regularized_gamma_q(a: float, x: float) -> float:
    """Compute ``Q(a, x)``, the upper regularized incomplete gamma."""

    if not math.isfinite(a) or not math.isfinite(x):
        return 0.0
    if a <= 0.0 or x < 0.0:
        raise ValueError("gamma arguments must satisfy a > 0 and x >= 0")
    if x == 0.0:
        return 1.0

    log_factor = -x + a * math.log(x) - math.lgamma(a)
    if x < a + 1.0:
        ap = a
        term = 1.0 / a
        total = term
        for _ in range(10000):
            ap += 1.0
            term *= x / ap
            total += term
            if abs(term) < abs(total) * 1.0e-15:
                break
        q = 1.0 - total * math.exp(log_factor)
        return min(1.0, max(0.0, q))

    fraction = _gamma_q_continued_fraction(a, x)
    q = math.exp(log_factor) * fraction
    return min(1.0, max(0.0, q))


def chi2_survival(statistic: float, degrees_of_freedom: int) -> float:
    """Survival function of the chi-square distribution.

    This is the p-value for a likelihood-ratio independence test.  The
    implementation uses the regularized incomplete gamma function and is
    valid without SciPy.
    """

    if degrees_of_freedom <= 0:
        return 1.0
    if math.isnan(statistic):
        return 1.0
    if math.isinf(statistic):
        return 0.0 if statistic > 0.0 else 1.0
    if statistic <= 0.0:
        return 1.0
    return _regularized_gamma_q(
        degrees_of_freedom / 2.0,
        statistic / 2.0,
    )


def _marginal_entropy(
    marginals: dict[Any, int], total: int
) -> float:
    if total <= 0:
        return 0.0
    terms = [frequency * _log_int(frequency) for frequency in marginals.values()]
    terms.sort()
    return _log_int(total) - math.fsum(terms) / total


def _result(
    *,
    status: AnalysisStatus,
    statistic: float = 0.0,
    degrees_of_freedom: int = 0,
    effect_size: float = 0.0,
    p_value: float = 1.0,
    total: int = 0,
    nonzero_cells: int = 0,
    active_shape: tuple[int, ...] = (),
    original_shape: tuple[int, ...] = (),
    mutual_information: float = 0.0,
    normalized_mutual_information: float = 0.0,
    alpha: float = 0.05,
    message: str = "",
) -> AnalysisResult:
    statistic = float(statistic)
    effect_size = float(effect_size)
    p_value = float(p_value)
    if not math.isfinite(statistic) or statistic < 0.0:
        statistic = 0.0
    elif statistic == 0.0:
        statistic = 0.0
    if not math.isfinite(effect_size):
        effect_size = 0.0
    effect_size = min(1.0, max(0.0, effect_size))
    if effect_size == 0.0:
        effect_size = 0.0
    if not math.isfinite(p_value):
        p_value = 0.0 if statistic > 0.0 else 1.0
    p_value = min(1.0, max(0.0, p_value))
    mutual_information = max(0.0, float(mutual_information))
    normalized_mutual_information = min(
        1.0, max(0.0, float(normalized_mutual_information))
    )
    return AnalysisResult(
        status=status,
        statistic=statistic,
        degrees_of_freedom=degrees_of_freedom,
        effect_size=effect_size,
        p_value=p_value,
        total=total,
        nonzero_cells=nonzero_cells,
        active_shape=tuple(active_shape),
        original_shape=tuple(original_shape),
        mutual_information=mutual_information,
        normalized_mutual_information=normalized_mutual_information,
        alpha=alpha,
        message=message,
    )


def analyze_table(
    table: SparseContingencyTable, *, alpha: float = 0.05
) -> AnalysisResult:
    """Analyze a sparse table and return an :class:`AnalysisResult`.

    Invalid inputs are represented by a structured status rather than an
    exception.  Zero-marginal levels are removed before the degrees of
    freedom and expected frequencies are computed.
    """

    if not isinstance(table, SparseContingencyTable):
        raise TypeError("table must be a SparseContingencyTable")
    if not (0.0 < alpha < 1.0):
        raise ValueError("alpha must lie strictly between zero and one")

    original_shape = table.shape
    cells = table.cells
    nonzero_cells = len(cells)
    accepted_total = sum(cells.values())

    if table.negative_records:
        example = table.negative_example
        detail = ""
        if example is not None:
            detail = f"; first rejected cell={example[0]!r}, count={example[1]}"
        message = (
            f"{table.negative_records} negative frequency record(s) rejected"
            + detail
        )
        return _result(
            status=AnalysisStatus.NEGATIVE_FREQUENCY,
            total=accepted_total,
            nonzero_cells=nonzero_cells,
            active_shape=original_shape,
            original_shape=original_shape,
            alpha=alpha,
            message=message,
        )

    if accepted_total <= 0 or nonzero_cells == 0:
        return _result(
            status=AnalysisStatus.EMPTY,
            total=0,
            nonzero_cells=0,
            active_shape=tuple(0 for _ in range(table.ndim)),
            original_shape=original_shape,
            alpha=alpha,
            message="table contains no positive frequencies",
        )

    margins: list[dict[Any, int]] = [dict() for _ in range(table.ndim)]
    for coord, frequency in cells.items():
        for axis, level in enumerate(coord):
            margins[axis][level] = margins[axis].get(level, 0) + frequency

    # Every level present in ``margins`` comes from a positive cell, so its
    # marginal is necessarily positive.  Counts alone are enough here; the
    # actual labels are not needed for dof, G2 or the effect size.
    active_counts = [len(margins[axis]) for axis in range(table.ndim)]

    active_shape = tuple(active_counts)

    if table.ndim < 2 or any(count < 2 for count in active_counts):
        return _result(
            status=AnalysisStatus.DEGENERATE,
            total=accepted_total,
            nonzero_cells=nonzero_cells,
            active_shape=active_shape,
            original_shape=original_shape,
            alpha=alpha,
            message=(
                "degenerate table: after zero-marginal stripping at least "
                "one axis has fewer than two levels"
            ),
        )

    # Scale normalization by the gcd of all cell frequencies.  This makes
    # G2 exactly linear under an integer scale factor and removes needless
    # magnitude before the floating-point logarithms are evaluated.
    scale = 0
    for frequency in cells.values():
        scale = math.gcd(scale, frequency)
    if scale == 0:
        scale = 1
    reduced_total = accepted_total // scale
    if scale == 1:
        reduced_margins = margins
    else:
        reduced_margins = [
            {
                level: frequency // scale
                for level, frequency in axis_margins.items()
            }
            for axis_margins in margins
        ]

    # An exact independent product table is recognized without floating
    # arithmetic.  This guarantees an exact zero rather than a tiny signed
    # round-off residue for arbitrary product distributions.
    expected_cell_count = _safe_product(active_counts)
    independent = expected_cell_count == nonzero_cells
    if independent:
        if table.ndim == 1:
            independent = False
        else:
            exponent_base = reduced_total ** (table.ndim - 1)
            for coord, frequency in cells.items():
                reduced_frequency = frequency // scale
                marginal_product = 1
                for axis, level in enumerate(coord):
                    marginal_product *= reduced_margins[axis][level]
                if reduced_frequency * exponent_base != marginal_product:
                    independent = False
                    break

    dof = _safe_product(count - 1 for count in active_counts)

    if independent:
        return _result(
            status=AnalysisStatus.OK,
            statistic=0.0,
            degrees_of_freedom=dof,
            effect_size=0.0,
            p_value=1.0,
            total=accepted_total,
            nonzero_cells=nonzero_cells,
            active_shape=active_shape,
            original_shape=original_shape,
            alpha=alpha,
            message="independent product table",
        )

    log_reduced_total = _log_int(reduced_total)
    log_terms: list[float] = []
    for coord, frequency in cells.items():
        reduced_frequency = frequency // scale
        log_numerator = _log_int(reduced_frequency) + (
            table.ndim - 1
        ) * log_reduced_total
        marginal_logs = sorted(
            _log_int(reduced_margins[axis][level])
            for axis, level in enumerate(coord)
        )
        log_denominator = math.fsum(marginal_logs)
        log_terms.append(
            reduced_frequency * (log_numerator - log_denominator)
        )

    # Sorting makes the floating-point summation depend only on the
    # multiset of cell terms.  Consequently row/column permutations, axis
    # permutations and transposition produce bit-for-bit identical sums.
    log_terms.sort()
    reduced_log_likelihood = math.fsum(log_terms)
    if reduced_log_likelihood < 0.0:
        reduced_log_likelihood = 0.0

    statistic = (2.0 * reduced_log_likelihood) * scale
    if statistic < 0.0:
        statistic = 0.0

    # Cramer's V.  Using reduced counts keeps the normalization identical
    # under frequency scaling; the explicit clamp handles the finite-sample
    # asymmetry between G2 and Pearson chi-square.
    denominator = reduced_total * min(count - 1 for count in active_counts)
    effect = (
        math.sqrt(2.0 * reduced_log_likelihood / denominator)
        if denominator
        else 0.0
    )
    effect = min(1.0, max(0.0, effect))

    mutual_information = reduced_log_likelihood / reduced_total
    entropies = [
        _marginal_entropy(reduced_margins[axis], reduced_total)
        for axis in range(table.ndim)
    ]
    minimum_entropy = min(entropies)
    if minimum_entropy > 0.0:
        normalized_mutual_information = mutual_information / minimum_entropy
    else:
        normalized_mutual_information = 0.0
    normalized_mutual_information = min(
        1.0, max(0.0, normalized_mutual_information)
    )

    p_value = chi2_survival(statistic, dof)
    return _result(
        status=AnalysisStatus.OK,
        statistic=statistic,
        degrees_of_freedom=dof,
        effect_size=effect,
        p_value=p_value,
        total=accepted_total,
        nonzero_cells=nonzero_cells,
        active_shape=active_shape,
        original_shape=original_shape,
        mutual_information=mutual_information,
        normalized_mutual_information=normalized_mutual_information,
        alpha=alpha,
        message="ok",
    )


def analyze(
    table: SparseContingencyTable, *, alpha: float = 0.05
) -> AnalysisResult:
    return analyze_table(table, alpha=alpha)


def analyze_contingency(
    table: SparseContingencyTable, *, alpha: float = 0.05
) -> AnalysisResult:
    return analyze_table(table, alpha=alpha)


def analyze_dense(
    matrix: Sequence[Sequence[Any]],
    *,
    row_labels: Sequence[Any] | None = None,
    col_labels: Sequence[Any] | None = None,
    labels: Sequence[Sequence[Any]] | None = None,
    alpha: float = 0.05,
) -> AnalysisResult:
    """Construct a two-way table from dense data and analyze it."""

    table = SparseContingencyTable.from_dense(
        matrix,
        row_labels=row_labels,
        col_labels=col_labels,
        labels=labels,
    )
    return analyze_table(table, alpha=alpha)


def analyze_matrix(
    matrix: Sequence[Sequence[Any]],
    *,
    row_labels: Sequence[Any] | None = None,
    col_labels: Sequence[Any] | None = None,
    labels: Sequence[Sequence[Any]] | None = None,
    alpha: float = 0.05,
) -> AnalysisResult:
    """Alias for :func:`analyze_dense`."""

    return analyze_dense(
        matrix,
        row_labels=row_labels,
        col_labels=col_labels,
        labels=labels,
        alpha=alpha,
    )


def likelihood_ratio_test(
    table: SparseContingencyTable, *, alpha: float = 0.05
) -> AnalysisResult:
    """Run the likelihood-ratio independence test."""

    return analyze_table(table, alpha=alpha)


def cramers_v(table: SparseContingencyTable) -> float:
    """Return the normalized association effect for a table."""

    return analyze_table(table).effect_size


def normalized_effect(table: SparseContingencyTable) -> float:
    """Return the normalized association effect for a table."""

    return analyze_table(table).effect_size


def from_records(
    records: Iterable[Sequence[Any]],
    *,
    ndim: int | None = None,
    labels: Sequence[Iterable[Any]] | None = None,
    name: str | None = None,
    strict: bool = False,
) -> SparseContingencyTable:
    return SparseContingencyTable.from_records(
        records,
        ndim=ndim,
        labels=labels,
        name=name,
        strict=strict,
    )


def merge_tables(
    *tables: SparseContingencyTable,
    in_place: bool = False,
) -> SparseContingencyTable:
    """Merge shards, preserving declared levels and negative-freq status."""

    tables = _unpack_shards(tables)
    if not tables:
        raise ValueError("at least one table is required")
    first = tables[0]
    if not isinstance(first, SparseContingencyTable):
        raise TypeError("all shards must be SparseContingencyTable instances")
    target = first if in_place else first.copy()
    for other in tables[1:]:
        target.update(other)
    return target


def merge_shards(
    *tables: SparseContingencyTable,
    in_place: bool = False,
) -> SparseContingencyTable:
    """Alias for :func:`merge_tables`."""

    return merge_tables(*tables, in_place=in_place)


def _result_as_csv(result: AnalysisResult) -> str:
    buffer = io.StringIO()
    writer = csv.writer(buffer)
    writer.writerow(
        [
            "status",
            "statistic",
            "degrees_of_freedom",
            "effect_size",
            "p_value",
            "significant",
            "total",
            "nonzero_cells",
            "active_shape",
            "original_shape",
            "mutual_information",
            "normalized_mutual_information",
            "message",
        ]
    )
    writer.writerow(
        [
            result.status.value,
            result.statistic,
            result.degrees_of_freedom,
            result.effect_size,
            result.p_value,
            result.significant,
            result.total,
            result.nonzero_cells,
            "x".join(str(value) for value in result.active_shape),
            "x".join(str(value) for value in result.original_shape),
            result.mutual_information,
            result.normalized_mutual_information,
            result.message,
        ]
    )
    return buffer.getvalue()


def export_statistics(
    table: SparseContingencyTable | AnalysisResult,
    *,
    format: str = "json",
    path: str | None = None,
    indent: int | None = 2,
    alpha: float = 0.05,
) -> str:
    """Export statistics as JSON or one-row CSV.

    The serialized text is always returned.  If ``path`` is supplied, the
    same text is also written there.
    """

    if isinstance(table, AnalysisResult):
        result = table
    else:
        result = analyze_table(table, alpha=alpha)
    normalized_format = format.lower()
    if normalized_format == "json":
        text = result.to_json(indent=indent)
    elif normalized_format == "csv":
        text = _result_as_csv(result)
    else:
        raise ValueError("format must be 'json' or 'csv'")

    if path is not None:
        with open(path, "w", encoding="utf-8", newline="") as handle:
            handle.write(text)
    return text
