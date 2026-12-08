"""Pure Python reference semantics for the TokenID suffix array."""

from __future__ import annotations

import operator
from typing import Iterable, List, Optional, Tuple

INT32_MIN = -(1 << 31)
INT32_MAX = (1 << 31) - 1
UINT32_MAX = (1 << 32) - 1


def _index_value(value: object, domain_signed: bool) -> int:
    try:
        converted = operator.index(value)
    except TypeError as error:
        raise TypeError("TokenID values must be integers") from error
    if domain_signed:
        if converted < INT32_MIN or converted > INT32_MAX:
            raise OverflowError(
                "TokenID value is outside the signed 32-bit range"
            )
        return converted
    if converted < 0 or converted > UINT32_MAX:
        raise OverflowError(
            "TokenID value is outside the unsigned 32-bit range"
        )
    return converted


def _coerce_tokens(tokens: Iterable[int]) -> Tuple[List[int], bool]:
    try:
        view = memoryview(tokens)  # type: ignore[arg-type]
    except TypeError:
        view = None
    if view is not None:
        if view.ndim != 1:
            raise TypeError("TokenID buffer must be one-dimensional")
        if view.itemsize != 4:
            raise TypeError(
                "TokenID buffer must have 4-byte integer items"
            )
    try:
        values = list(tokens)
    except TypeError as error:
        raise TypeError(
            "TokenID sequence must be an iterable of integers"
        ) from error

    raw_values: List[int] = []
    for item in values:
        try:
            raw_values.append(operator.index(item))
        except TypeError as error:
            raise TypeError("TokenID values must be integers") from error

    minimum = min(raw_values, default=0)
    maximum = max(raw_values, default=0)
    if minimum < INT32_MIN or maximum > UINT32_MAX:
        raise OverflowError(
            "TokenID value is outside the supported 32-bit integer range"
        )
    signed = minimum < 0
    if signed and maximum > INT32_MAX:
        raise OverflowError(
            "A signed TokenID sequence cannot mix negative values "
            "with values above INT32_MAX"
        )
    return [int(value) for value in raw_values], signed


def _coerce_pattern(pattern: object, domain_signed: bool) -> List[int]:
    if isinstance(pattern, int):
        return [_index_value(pattern, domain_signed)]
    try:
        view = memoryview(pattern)  # type: ignore[arg-type]
    except TypeError:
        view = None
    if view is not None:
        if view.ndim != 1:
            raise TypeError("Substring buffer must be one-dimensional")
        if view.itemsize != 4:
            raise TypeError(
                "Substring buffer must have 4-byte integer items"
            )
    try:
        values = list(pattern)  # type: ignore[arg-type]
    except TypeError as error:
        try:
            operator.index(pattern)
        except TypeError:
            pass
        else:
            return [_index_value(pattern, domain_signed)]
        raise TypeError(
            "Substring must be an iterable of TokenID integers"
        ) from error
    return [_index_value(value, domain_signed) for value in values]


class ReferenceSuffixArray:
    """Small, deliberately simple implementation used as semantic oracle."""

    __slots__ = ("_tokens", "_signed", "sa", "lcp")

    def __init__(self, tokens: Iterable[int]) -> None:
        self._tokens, self._signed = _coerce_tokens(tokens)
        length = len(self._tokens)
        text = self._tokens
        self.sa = sorted(range(length), key=lambda start: text[start:])

        lcp = [0] * length
        for i in range(1, length):
            left = self.sa[i - 1]
            right = self.sa[i]
            common = 0
            limit = length - max(left, right)
            while (
                common < limit
                and text[left + common] == text[right + common]
            ):
                common += 1
            lcp[i] = common
        self.lcp = lcp

    @property
    def suffix_array(self) -> List[int]:
        return list(self.sa)

    @property
    def length(self) -> int:
        return len(self._tokens)

    def __len__(self) -> int:
        return self.length

    def substring_offsets(self, pattern: object) -> List[int]:
        needle = _coerce_pattern(pattern, self._signed)
        if not needle or len(needle) > len(self._tokens):
            return []
        offsets = []
        text = self._tokens
        limit = len(text) - len(needle) + 1
        for start in range(limit):
            if text[start : start + len(needle)] == needle:
                offsets.append(start)
        return offsets

    def substring_count(self, pattern: object) -> int:
        return len(self.substring_offsets(pattern))

    def substring_offsets_batch(
        self, patterns: Iterable[object]
    ) -> List[List[int]]:
        return [self.substring_offsets(pattern) for pattern in patterns]

    def substring_counts(self, patterns: Iterable[object]) -> List[int]:
        return [self.substring_count(pattern) for pattern in patterns]

    def _maximal_repeat_pair(
        self, min_length: int, strict: bool
    ) -> Optional[Tuple[int, int, int]]:
        if min_length < 0:
            raise ValueError("min_length must be a non-negative integer")
        if self.length < 2:
            return None

        best: Optional[Tuple[int, int, int]] = None
        for i in range(1, self.length):
            length = self.lcp[i]
            if length < min_length:
                continue
            if strict and length == min_length:
                continue
            first = min(self.sa[i - 1], self.sa[i])
            second = max(self.sa[i - 1], self.sa[i])
            if (
                best is None
                or length > best[2]
                or (length == best[2] and first < best[0])
                or (length == best[2] and first == best[0] and second < best[1])
            ):
                best = (first, second, length)
        return best if best is not None and best[2] > 0 else None

    def maximal_repeat_pair(
        self, min_length: int = 1, strict: bool = False
    ) -> Optional[Tuple[int, int, int]]:
        return self._maximal_repeat_pair(int(min_length), bool(strict))

    def maximal_repeat(
        self, min_length: int = 1, strict: bool = False
    ) -> Optional[Tuple[int, int]]:
        pair = self._maximal_repeat_pair(int(min_length), bool(strict))
        if pair is None:
            return None
        return (pair[0], pair[2])


SuffixArray = ReferenceSuffixArray

__all__ = ["ReferenceSuffixArray", "SuffixArray"]
