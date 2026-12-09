"""Small, dependency-free exact fallback used only if the native core is absent."""

from __future__ import annotations

from typing import Any


def _lookback(max_gap: int | None, gap_distance_mode: bool) -> int | None:
    if max_gap is None:
        return None
    return max_gap if gap_distance_mode else max_gap + 1


def mine_pure(
    sequences: list[Any],
    min_support: int,
    max_length: int | None,
    max_gap: int | None,
    gap_distance_mode: bool,
) -> list[dict[str, Any]]:
    lookback = _lookback(max_gap, gap_distance_mode)
    statistics: dict[tuple[int, ...], list[int]] = {}

    for sequence in sequences:
        events = [int(event) for event in sequence]
        first_positions: dict[tuple[int, ...], int] = {}
        sequence_limit = len(events) if max_length is None else max_length

        def walk(
            next_start: int,
            previous_position: int | None,
            pattern: list[int],
            first_start: int | None,
        ) -> None:
            if pattern:
                key = tuple(pattern)
                current = first_positions.get(key)
                if current is None or first_start < current:
                    first_positions[key] = int(first_start)

            if len(pattern) >= sequence_limit:
                return

            for position in range(next_start, len(events)):
                if previous_position is not None and lookback is not None:
                    distance = position - previous_position
                    if distance > lookback:
                        break
                pattern.append(events[position])
                walk(
                    position + 1,
                    position,
                    pattern,
                    position if first_start is None else first_start,
                )
                pattern.pop()

        walk(0, None, [], None)

        for pattern, first_position in first_positions.items():
            aggregate = statistics.get(pattern)
            if aggregate is None:
                statistics[pattern] = [1, first_position]
            else:
                aggregate[0] += 1
                aggregate[1] += first_position

    frequent = [
        (pattern, support, first_sum)
        for pattern, (support, first_sum) in statistics.items()
        if support >= min_support
        and (max_length is None or len(pattern) <= max_length)
    ]

    closed: list[tuple[tuple[int, ...], int, int]] = []
    for index, (pattern, support, first_sum) in enumerate(frequent):
        is_closed = True
        for other_index, (other, other_support, _) in enumerate(frequent):
            if index == other_index or len(other) <= len(pattern):
                continue
            if other_support != support:
                continue
            matched = 0
            for event in other:
                if matched < len(pattern) and pattern[matched] == event:
                    matched += 1
            if matched == len(pattern):
                is_closed = False
                break
        if is_closed:
            closed.append((pattern, support, first_sum))

    closed.sort(key=lambda item: (-item[1], item[0]))
    return [
        {
            "pattern": list(pattern),
            "support": support,
            "first_position_sum": first_sum,
            "first_position_mean": first_sum / support,
        }
        for pattern, support, first_sum in closed
    ]
