"""Public Python API and input validation for seqclosed."""

from __future__ import annotations

import array
import numbers
from typing import Any, Iterable, Sequence

from . import _native
from ._pure import mine_pure

__all__ = ["ClosedPattern", "mine_closed_sequences", "mine_closed_patterns",
           "mine_flat_sequences"]


class ClosedPattern(dict):
    """A closed pattern record with mapping and attribute access."""

    def __init__(
        self,
        pattern: Sequence[int],
        support: int,
        first_position_mean: float,
        first_position_sum: int | None = None,
    ) -> None:
        super().__init__(
            pattern=[int(event) for event in pattern],
            support=int(support),
            first_position_mean=float(first_position_mean),
        )
        self.first_position_sum = (
            None if first_position_sum is None else int(first_position_sum)
        )

    @property
    def pattern(self) -> list[int]:
        return self["pattern"]

    @property
    def support(self) -> int:
        return self["support"]

    @property
    def first_position_mean(self) -> float:
        return self["first_position_mean"]

    def __repr__(self) -> str:
        return (
            "ClosedPattern(pattern={!r}, support={!r}, "
            "first_position_mean={!r})".format(
                self["pattern"], self["support"], self["first_position_mean"]
            )
        )


def _integer(value: Any, name: str) -> int:
    if isinstance(value, bool):
        return int(value)
    if isinstance(value, numbers.Integral):
        return int(value)
    if isinstance(value, float) and value.is_integer():
        return int(value)
    raise TypeError(f"{name} must be an integer")


def _normalize_gap_mode(gap_mode: str) -> bool:
    mode = str(gap_mode).strip().lower().replace("-", "_")
    if mode in {"skipped", "intervening", "count", "events_between", "default"}:
        return False
    if mode in {"distance", "index", "position_distance", "positions"}:
        return True
    raise ValueError(
        "gap_mode must be 'skipped' (events between matches) or "
        "'distance' (index difference)"
    )


def _resolve_optional(
    primary: Any, aliases: Iterable[Any]
) -> Any:
    if primary is not None:
        return primary
    for candidate in aliases:
        if candidate is not None:
            return candidate
    return None


def _validate_parameters(
    min_support: Any,
    max_length: Any,
    max_gap: Any,
    gap_mode: str,
    position_base: int,
    backend: str,
) -> tuple[int, int | None, int | None, bool]:
    try:
        support = _integer(min_support, "min_support")
    except TypeError as exc:
        raise TypeError("min_support must be a positive integer") from exc
    if support <= 0:
        raise ValueError("min_support must be a positive absolute support count")

    length = None
    if max_length is not None:
        length = _integer(max_length, "max_length")
        if length <= 0:
            raise ValueError("max_length must be a positive integer when provided")

    gap = None
    if max_gap is not None:
        gap = _integer(max_gap, "max_gap")
        if gap < 0:
            raise ValueError("max_gap must be non-negative")

    distance_mode = _normalize_gap_mode(gap_mode)
    if position_base not in (0, 1):
        raise ValueError("position_base must be 0 for zero-based indices or 1")
    if backend not in {"auto", "native", "pure"}:
        raise ValueError("backend must be 'auto', 'native', or 'pure'")
    return support, length, gap, distance_mode


def _wrap_records(
    records: list[dict[str, Any]], position_base: int
) -> list[ClosedPattern]:
    wrapped = [
        ClosedPattern(
            record["pattern"],
            record["support"],
            record["first_position_mean"] + (1.0 if position_base == 1 else 0.0),
            record.get("first_position_sum"),
        )
        for record in records
    ]
    wrapped.sort(key=lambda record: (-record["support"], record["pattern"]))
    return wrapped


def _pack_sequences(sequences: Sequence[Sequence[int]]) -> tuple[array.array, array.array]:
    events = array.array("I")
    offsets = array.array("Q", [0])

    for sequence_index, sequence in enumerate(sequences):
        try:
            events.extend(sequence)
        except OverflowError as exc:
            negative = False
            try:
                negative = any(
                    isinstance(event, numbers.Integral) and int(event) < 0
                    for event in sequence
                )
            except TypeError:
                negative = False
            if negative:
                raise ValueError(
                    f"sequence {sequence_index} contains a negative event id; "
                    "event ids must be non-negative integers"
                ) from exc
            raise ValueError(
                f"sequence {sequence_index} contains an event id outside the "
                "supported non-negative uint32 range"
            ) from exc
        except TypeError as exc:
            raise TypeError(
                f"sequence {sequence_index} must contain integer event ids"
            ) from exc
        offsets.append(len(events))

    return events, offsets


def _validate_event_ids(sequences: Sequence[Sequence[int]]) -> None:
    for sequence_index, sequence in enumerate(sequences):
        for event in sequence:
            try:
                event_id = _integer(event, f"sequence {sequence_index} event id")
            except TypeError as exc:
                raise TypeError(
                    f"sequence {sequence_index} must contain integer event ids"
                ) from exc
            if event_id < 0:
                raise ValueError(
                    f"sequence {sequence_index} contains a negative event id "
                    f"{event_id}; event ids must be non-negative integers"
                )


def mine_closed_sequences(
    sequences: Iterable[Sequence[int]],
    min_support: int,
    max_length: int | None = None,
    max_gap: int | None = None,
    *,
    max_len: int | None = None,
    max_pattern_length: int | None = None,
    gap: int | None = None,
    max_interval: int | None = None,
    gap_mode: str = "skipped",
    position_base: int = 0,
    one_based_positions: bool = False,
    backend: str = "auto",
    **kwargs: Any,
) -> list[ClosedPattern]:
    """Mine all closed frequent subsequences.

    Parameters
    ----------
    sequences:
        A non-empty sequence of event sequences.  Each event is a non-negative
        integer.  Repeated events inside one sequence are allowed.
    min_support:
        Absolute minimum number of input sequences containing a pattern.
    max_length:
        Maximum pattern length in events; ``None`` means no length cap.
    max_gap:
        Maximum number of skipped events between consecutive pattern matches
        (default mode).  ``0`` means adjacent events only.  ``None`` means
        no gap constraint.
    gap_mode:
        ``"skipped"`` (default) or ``"distance"`` where ``max_gap`` is the
        maximum index difference between matched positions.
    position_base:
        Return zero-based first positions by default.  Use ``1`` for
        one-based positions in ``first_position_mean``.
    backend:
        ``"auto"`` uses the bundled C++ core and falls back to pure Python
        only if the native library is unavailable.
    """
    if one_based_positions:
        position_base = 1

    min_support = _resolve_optional(
        min_support,
        (
            kwargs.pop("min_sup", None),
            kwargs.pop("minsup", None),
            kwargs.pop("minimum_support", None),
            kwargs.pop("support_threshold", None),
            kwargs.pop("min_count", None),
        ),
    )
    resolved_length = _resolve_optional(
        max_length, (max_len, max_pattern_length)
    )
    resolved_gap = _resolve_optional(max_gap, (gap, max_interval))
    resolved_length = _resolve_optional(
        resolved_length,
        (
            kwargs.pop("max_pattern_len", None),
            kwargs.pop("pattern_max_length", None),
            kwargs.pop("max_size", None),
        ),
    )
    resolved_gap = _resolve_optional(
        resolved_gap,
        (
            kwargs.pop("gap_limit", None),
            kwargs.pop("max_gap_count", None),
            kwargs.pop("maximum_gap", None),
        ),
    )
    if kwargs:
        raise TypeError(
            f"unexpected keyword argument(s): {', '.join(sorted(kwargs))}"
        )
    support, length, gap_limit, distance_mode = _validate_parameters(
        min_support, resolved_length, resolved_gap, gap_mode,
        position_base, backend,
    )

    if isinstance(sequences, list):
        materialized_sequences = sequences
    else:
        try:
            materialized_sequences = list(sequences)
        except TypeError as exc:
            raise TypeError(
                "sequences must be an iterable of event sequences"
            ) from exc

    if len(materialized_sequences) == 0:
        raise ValueError("sequences must contain at least one event sequence")

    if backend == "pure":
        _validate_event_ids(materialized_sequences)
        records = mine_pure(
            materialized_sequences,
            support,
            length,
            gap_limit,
            distance_mode,
        )
        return _wrap_records(records, position_base)

    try:
        events, offsets = _pack_sequences(materialized_sequences)
        records = _native.mine_u32(
            events,
            offsets,
            len(materialized_sequences),
            support,
            length,
            gap_limit,
            distance_mode,
        )
    except _native.NativeUnavailable:
        if backend == "native":
            raise
        _validate_event_ids(materialized_sequences)
        records = mine_pure(
            materialized_sequences,
            support,
            length,
            gap_limit,
            distance_mode,
        )

    return _wrap_records(records, position_base)


def mine_flat_sequences(
    events: Iterable[int],
    offsets: Iterable[int],
    min_support: int,
    max_length: int | None = None,
    max_gap: int | None = None,
    *,
    gap_mode: str = "skipped",
    position_base: int = 0,
    backend: str = "auto",
) -> list[ClosedPattern]:
    """Mine a compact CSR-like representation.

    ``events`` contains all event IDs concatenated; ``offsets`` has
    ``sequence_count + 1`` entries and ``offsets[i]`` is the start of
    sequence ``i``.
    """
    support, length, gap_limit, distance_mode = _validate_parameters(
        min_support, max_length, max_gap, gap_mode, position_base, backend
    )

    event_array = (
        events
        if isinstance(events, array.array) and events.typecode == "I"
        else array.array("I", events)
    )
    offset_array = (
        offsets
        if isinstance(offsets, array.array) and offsets.typecode == "Q"
        else array.array("Q", offsets)
    )
    if len(offset_array) < 1 or offset_array[0] != 0:
        raise ValueError("offsets must start with zero")
    sequence_count = len(offset_array) - 1
    if sequence_count == 0:
        raise ValueError("sequences must contain at least one event sequence")
    for index in range(sequence_count):
        if offset_array[index] > offset_array[index + 1]:
            raise ValueError("offsets must be non-decreasing")
    if offset_array[-1] > len(event_array):
        raise ValueError("offsets reference events beyond the event buffer")

    if backend == "pure":
        nested_sequences = [
            event_array[start:end]
            for start, end in zip(offset_array[:-1], offset_array[1:])
        ]
        records = mine_pure(
            nested_sequences, support, length, gap_limit, distance_mode
        )
        return _wrap_records(records, position_base)

    records = _native.mine_u32(
        event_array,
        offset_array,
        sequence_count,
        support,
        length,
        gap_limit,
        distance_mode,
    )
    return _wrap_records(records, position_base)


mine_closed_patterns = mine_closed_sequences
