"""Importable TokenID suffix index with native suffix-array acceleration."""

from __future__ import annotations

from typing import Iterable, List, Optional, Tuple

from ._reference import ReferenceSuffixArray

_build_error: Optional[BaseException] = None
__version__ = "0.1.0"
try:
    from . import _native  # type: ignore
except ImportError as import_error:
    try:
        from ._build import build_native

        _native = build_native()
    except Exception as build_error:  # pragma: no cover - environment fallback
        _native = None
        _build_error = build_error

NATIVE_AVAILABLE = _native is not None
BACKEND = "native-c++" if NATIVE_AVAILABLE else "python-reference"
backend = BACKEND


class SuffixArray:
    """Suffix index over a one-dimensional 32-bit TokenID sequence.

    Buffer-protocol inputs are read directly, including disjoint stride views.
    Python sequences are copied once into a compact 32-bit array.
    """

    __slots__ = ("_index",)

    def __init__(self, tokens: Iterable[int]) -> None:
        backend_type = (
            _native.SuffixArray if _native is not None else ReferenceSuffixArray
        )
        self._index = backend_type(tokens)

    @property
    def suffix_array(self) -> List[int]:
        return self._index.suffix_array

    @property
    def sa(self) -> List[int]:
        return self._index.suffix_array

    @property
    def lcp(self) -> List[int]:
        return self._index.lcp

    @property
    def lcp_array(self) -> List[int]:
        return self._index.lcp

    @property
    def length(self) -> int:
        return self._index.length

    @property
    def n(self) -> int:
        return self._index.length

    def __len__(self) -> int:
        return self._index.length

    def __repr__(self) -> str:
        return f"SuffixArray(length={len(self)}, backend={BACKEND!r})"

    def substring_count(self, pattern: object) -> int:
        return self._index.substring_count(pattern)

    def substring_counts(self, patterns: Iterable[object]) -> List[int]:
        return self._index.substring_counts(patterns)

    def substring_offsets(self, pattern: object) -> List[int]:
        return self._index.substring_offsets(pattern)

    def substring_offsets_batch(
        self, patterns: Iterable[object]
    ) -> List[List[int]]:
        return self._index.substring_offsets_batch(patterns)

    def maximal_repeat(
        self, min_length: int = 1, strict: bool = False
    ) -> Optional[Tuple[int, int]]:
        return self._index.maximal_repeat(min_length, strict=strict)

    def maximal_repeat_pair(
        self, min_length: int = 1, strict: bool = False
    ) -> Optional[Tuple[int, int, int]]:
        return self._index.maximal_repeat_pair(min_length, strict=strict)

    def maximal_repeat_interval(
        self, min_length: int = 1, strict: bool = False
    ) -> Optional[Tuple[int, int]]:
        result = self.maximal_repeat(min_length, strict=strict)
        if result is None:
            return None
        return (result[0], result[0] + result[1])

    count = substring_count
    count_many = substring_counts
    occurrences = substring_offsets
    all_offsets = substring_offsets
    offsets = substring_offsets
    positions = substring_offsets
    find_all = substring_offsets
    find = substring_offsets
    longest_repeat = maximal_repeat
    max_repeat = maximal_repeat

    SubstringCount = substring_count
    SubstringCounts = substring_counts
    SubstringPositions = substring_offsets
    SubstringOffsets = substring_offsets
    MaximalRepeat = maximal_repeat
    MaximalRepeatPair = maximal_repeat_pair
    MaximalRepeatInterval = maximal_repeat_interval


PythonSuffixArray = ReferenceSuffixArray
SuffixArrayReference = ReferenceSuffixArray
TokenSuffixArray = SuffixArray
SuffixIndex = SuffixArray


def _coerce_index(value: object) -> SuffixArray:
    if isinstance(value, SuffixArray):
        return value
    backend_types = [ReferenceSuffixArray]
    if _native is not None:
        backend_types.append(_native.SuffixArray)
    if isinstance(value, tuple(backend_types)):
        wrapper = object.__new__(SuffixArray)
        wrapper._index = value
        return wrapper
    return SuffixArray(value)  # type: ignore[arg-type]


def build_suffix_array(tokens: Iterable[int]) -> SuffixArray:
    return SuffixArray(tokens)


build = build_suffix_array


def suffix_array(tokens: object) -> List[int]:
    return _coerce_index(tokens).suffix_array


def lcp_array(tokens: object) -> List[int]:
    return _coerce_index(tokens).lcp


def SubstringCount(index: object, pattern: object) -> int:
    return _coerce_index(index).substring_count(pattern)


def SubstringCounts(index: object, patterns: Iterable[object]) -> List[int]:
    return _coerce_index(index).substring_counts(patterns)


def SubstringOffsets(index: object, pattern: object) -> List[int]:
    return _coerce_index(index).substring_offsets(pattern)


def SubstringPositions(index: object, pattern: object) -> List[int]:
    return _coerce_index(index).substring_offsets(pattern)


def MaximalRepeat(
    index: object, min_length: int = 1, strict: bool = False
) -> Optional[Tuple[int, int]]:
    return _coerce_index(index).maximal_repeat(min_length, strict=strict)


def MaximalRepeatPair(
    index: object, min_length: int = 1, strict: bool = False
) -> Optional[Tuple[int, int, int]]:
    return _coerce_index(index).maximal_repeat_pair(min_length, strict=strict)


def substring_count(index: object, pattern: object) -> int:
    return _coerce_index(index).substring_count(pattern)


def substring_counts(index: object, patterns: Iterable[object]) -> List[int]:
    return _coerce_index(index).substring_counts(patterns)


def substring_offsets(index: object, pattern: object) -> List[int]:
    return _coerce_index(index).substring_offsets(pattern)


def maximal_repeat(
    index: object, min_length: int = 1, strict: bool = False
) -> Optional[Tuple[int, int]]:
    return _coerce_index(index).maximal_repeat(min_length, strict=strict)


def maximal_repeat_pair(
    index: object, min_length: int = 1, strict: bool = False
) -> Optional[Tuple[int, int, int]]:
    return _coerce_index(index).maximal_repeat_pair(min_length, strict=strict)


__all__ = [
    "BACKEND",
    "NATIVE_AVAILABLE",
    "__version__",
    "PythonSuffixArray",
    "ReferenceSuffixArray",
    "SuffixArray",
    "SuffixArrayReference",
    "SuffixIndex",
    "SubstringCount",
    "SubstringCounts",
    "SubstringOffsets",
    "SubstringPositions",
    "TokenSuffixArray",
    "MaximalRepeat",
    "MaximalRepeatPair",
    "build",
    "build_suffix_array",
    "backend",
    "lcp_array",
    "maximal_repeat",
    "maximal_repeat_pair",
    "substring_count",
    "substring_counts",
    "substring_offsets",
    "suffix_array",
]
