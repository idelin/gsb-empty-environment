"""Description of an uneven partition of a normalized feature dimension.

The training engine hands the normalization kernel a sequence of shard sizes
for one ``ShardedDim``.  The helpers in this module keep that description in
one place and validate it before any tensor work starts.
"""

from __future__ import annotations

from collections.abc import Iterator, Sequence


def _as_int(value: object, what: str) -> int:
    if isinstance(value, bool):
        raise TypeError(f"{what} must be an integer, got bool")
    try:
        result = int(value)
    except (TypeError, ValueError) as exc:
        raise TypeError(f"{what} must be an integer, got {value!r}") from exc
    if result != value:
        raise ValueError(f"{what} must be exactly an integer, got {value!r}")
    return result


class ShardedDim:
    """An ordered, contiguous partition of ``[0, total_size)``.

    Parameters
    ----------
    total_size:
        Full size of the dimension being normalized.
    sizes:
        Shard lengths, in order.  Their sum must equal ``total_size``.
    boundaries:
        Alternative representation ``[0, end_0, end_1, ..., total_size]``.
    num_shards:
        If ``sizes`` is not supplied, split the dimension into this many
        nearly equal shards.

    The class deliberately accepts both sizes and boundaries because engines
    commonly carry either representation.  Zero-length shards are tolerated
    and skipped by the numerical kernel.
    """

    __slots__ = ("total_size", "sizes")

    def __init__(
        self,
        total_size: int,
        sizes: Sequence[int] | None = None,
        *,
        boundaries: Sequence[int] | None = None,
        num_shards: int | None = None,
        shard_sizes: Sequence[int] | None = None,
    ) -> None:
        if (
            not isinstance(total_size, int)
            and sizes is None
            and boundaries is None
            and num_shards is None
            and shard_sizes is None
        ):
            sizes = list(total_size)
            total_size = sum(_as_int(item, "shard size") for item in sizes)
        if sizes is None and shard_sizes is not None:
            sizes = shard_sizes
        total_size = _as_int(total_size, "total_size")
        if total_size < 0:
            raise ValueError("total_size must be non-negative")

        if sizes is not None and boundaries is not None:
            raise ValueError("pass either sizes or boundaries, not both")

        if boundaries is not None:
            bounds = [_as_int(item, "boundary") for item in boundaries]
            if not bounds:
                raise ValueError("boundaries must not be empty")
            if bounds[0] != 0 or bounds[-1] != total_size:
                raise ValueError(
                    "boundaries must start at 0 and end at total_size"
                )
            for left, right in zip(bounds, bounds[1:]):
                if right < left:
                    raise ValueError("boundaries must be non-decreasing")
            sizes = [right - left for left, right in zip(bounds, bounds[1:])]
        elif sizes is None:
            if num_shards is None:
                sizes = [total_size]
            else:
                num_shards = _as_int(num_shards, "num_shards")
                if num_shards < 1:
                    raise ValueError("num_shards must be positive")
                base, remainder = divmod(total_size, num_shards)
                sizes = [base + 1] * remainder + [base] * (num_shards - remainder)
        else:
            raw = list(sizes)
            if raw and all(isinstance(item, (tuple, list)) for item in raw):
                ranges = []
                expected = 0
                for item in raw:
                    if len(item) != 2:
                        raise ValueError(
                            "range shards must contain (start, end) pairs"
                        )
                    start = _as_int(item[0], "shard start")
                    end = _as_int(item[1], "shard end")
                    if start != expected:
                        raise ValueError(
                            "range shards must be contiguous and start at 0"
                        )
                    if end < start:
                        raise ValueError("shard end must be >= shard start")
                    ranges.append((start, end))
                    expected = end
                if expected != total_size:
                    raise ValueError(
                        f"range shards end at {expected}, expected {total_size}"
                    )
                sizes = [end - start for start, end in ranges]
            else:
                sizes = [_as_int(item, "shard size") for item in raw]

        if not sizes:
            raise ValueError("at least one shard is required")
        if any(size < 0 for size in sizes):
            raise ValueError("shard sizes must be non-negative")
        if sum(sizes) != total_size:
            raise ValueError(
                f"shard sizes sum to {sum(sizes)}, expected {total_size}"
            )
        self.total_size = total_size
        self.sizes = tuple(sizes)

    @classmethod
    def from_sizes(cls, total_size: int, sizes: Sequence[int]) -> "ShardedDim":
        return cls(total_size, sizes)

    @classmethod
    def from_boundaries(
        cls, total_size: int, boundaries: Sequence[int]
    ) -> "ShardedDim":
        return cls(total_size, boundaries=boundaries)

    @classmethod
    def from_ranges(
        cls, total_size: int, ranges: Sequence[Sequence[int]]
    ) -> "ShardedDim":
        return cls(total_size, ranges)

    @classmethod
    def from_offsets(
        cls, total_size: int, offsets: Sequence[int]
    ) -> "ShardedDim":
        return cls(total_size, boundaries=offsets)

    @classmethod
    def from_uniform(cls, total_size: int, num_shards: int) -> "ShardedDim":
        return cls(total_size, num_shards=num_shards)

    @classmethod
    def from_max_size(cls, total_size: int, max_size: int) -> "ShardedDim":
        max_size = _as_int(max_size, "max_size")
        if max_size < 1:
            raise ValueError("max_size must be positive")
        sizes = []
        remaining = total_size
        while remaining:
            step = min(max_size, remaining)
            sizes.append(step)
            remaining -= step
        if not sizes:
            sizes = [0]
        return cls(total_size, sizes)

    @classmethod
    def from_ratios(cls, total_size: int, ratios: Sequence[float]) -> "ShardedDim":
        """Partition using ratios and the largest-remainder method."""
        ratios = [float(ratio) for ratio in ratios]
        if not ratios:
            raise ValueError("at least one ratio is required")
        if any(ratio < 0 for ratio in ratios):
            raise ValueError("ratios must be non-negative")
        total_ratio = sum(ratios)
        if total_ratio <= 0:
            raise ValueError("ratios must have a positive sum")
        exact = [total_size * ratio / total_ratio for ratio in ratios]
        floors = [int(value) for value in exact]
        remainder = total_size - sum(floors)
        order = sorted(
            range(len(ratios)),
            key=lambda index: (-(exact[index] - floors[index]), index),
        )
        for index in order[:remainder]:
            floors[index] += 1
        return cls(total_size, floors)

    @property
    def size(self) -> int:
        return self.total_size

    @property
    def total(self) -> int:
        return self.total_size

    @property
    def shard_sizes(self) -> tuple[int, ...]:
        return self.sizes

    @property
    def boundaries(self) -> tuple[int, ...]:
        result = [0]
        for size in self.sizes:
            result.append(result[-1] + size)
        return tuple(result)

    @property
    def offsets(self) -> tuple[int, ...]:
        return self.boundaries[:-1]

    def ranges(self) -> tuple[tuple[int, int], ...]:
        result = []
        start = 0
        for size in self.sizes:
            result.append((start, start + size))
            start += size
        return tuple(result)

    @property
    def num_shards(self) -> int:
        return len(self.sizes)

    @property
    def shard_ranges(self) -> tuple[tuple[int, int], ...]:
        return self.ranges()

    def __len__(self) -> int:
        return len(self.sizes)

    def __iter__(self) -> Iterator[tuple[int, int]]:
        return iter(self.ranges())

    def __getitem__(self, index):
        return self.ranges()[index]

    def __repr__(self) -> str:
        return f"ShardedDim(total_size={self.total_size}, sizes={self.sizes!r})"


def normalize_shards(
    spec: "ShardedDim | Sequence[int] | Sequence[Sequence[int]] | int | None",
    total_size: int,
    *,
    max_shard_size: int | None = None,
) -> ShardedDim:
    """Coerce common shard descriptions into a :class:`ShardedDim`.

    Accepted forms:

    * ``ShardedDim``
    * shard sizes, e.g. ``[7, 13, 5]``
    * boundaries, e.g. ``[0, 7, 20, 25]``
    * half-open ranges, e.g. ``[(0, 7), (7, 20), (20, 25)]``
    * an integer number of near-equal shards
    * ``None``, which uses ``max_shard_size`` or a single shard
    """
    if isinstance(spec, ShardedDim):
        if spec.total_size != total_size:
            raise ValueError(
                f"ShardedDim covers {spec.total_size} features, tensor has {total_size}"
            )
        return spec

    if not isinstance(spec, (int, Sequence)) and hasattr(spec, "ranges"):
        ranges_value = getattr(spec, "ranges")
        ranges = tuple(ranges_value() if callable(ranges_value) else ranges_value)
        return ShardedDim(
            total_size,
            [(int(start), int(end)) for start, end in ranges],
        )

    if not isinstance(spec, (int, Sequence, str, bytes)):
        if hasattr(spec, "tolist"):
            candidate = spec.tolist()
            if isinstance(candidate, list):
                spec = candidate
        elif hasattr(spec, "shard_sizes"):
            candidate = getattr(spec, "shard_sizes")
            spec = candidate() if callable(candidate) else candidate
        elif hasattr(spec, "sizes"):
            candidate = getattr(spec, "sizes")
            spec = candidate() if callable(candidate) else candidate
        elif hasattr(spec, "boundaries"):
            candidate = getattr(spec, "boundaries")
            spec = candidate() if callable(candidate) else candidate

    if spec is None:
        if max_shard_size is not None:
            return ShardedDim.from_max_size(total_size, max_shard_size)
        return ShardedDim(total_size, [total_size])

    if isinstance(spec, int) and not isinstance(spec, bool):
        return ShardedDim.from_uniform(total_size, spec)

    try:
        items = list(spec)
    except TypeError as exc:
        raise TypeError(f"unsupported shard specification {spec!r}") from exc

    if not items:
        raise ValueError("shard specification must not be empty")

    if all(isinstance(item, (tuple, list)) for item in items):
        ranges = []
        expected = 0
        for item in items:
            if len(item) != 2:
                raise ValueError("range shards must contain (start, end) pairs")
            start = _as_int(item[0], "shard start")
            end = _as_int(item[1], "shard end")
            if start != expected:
                raise ValueError(
                    "range shards must be contiguous and start at 0"
                )
            if end < start:
                raise ValueError("shard end must be >= shard start")
            ranges.append((start, end))
            expected = end
        if expected != total_size:
            raise ValueError(
                f"range shards end at {expected}, expected {total_size}"
            )
        return ShardedDim(total_size, [end - start for start, end in ranges])

    values = [_as_int(item, "shard entry") for item in items]
    if (
        len(values) >= 2
        and values[0] == 0
        and values[-1] == total_size
        and all(right >= left for left, right in zip(values, values[1:]))
    ):
        return ShardedDim(total_size, boundaries=values)
    return ShardedDim(total_size, values)


def as_sharded_dim(
    spec: "ShardedDim | Sequence[int] | Sequence[Sequence[int]] | int | None",
    total_size: int,
    *,
    max_shard_size: int | None = None,
) -> ShardedDim:
    """Alias kept for callers that use the engine's helper name."""
    return normalize_shards(spec, total_size, max_shard_size=max_shard_size)


def iter_ranges(
    spec: "ShardedDim | Sequence[int] | Sequence[Sequence[int]] | int | None",
    total_size: int,
    *,
    max_shard_size: int | None = None,
) -> Iterator[tuple[int, int]]:
    return iter(normalize_shards(spec, total_size, max_shard_size=max_shard_size))
