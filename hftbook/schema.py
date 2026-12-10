"""Canonical event/feature schema for :mod:`hftbook`.

The native core speaks a compact columnar ABI.  This module defines the
stable feature column layout, the compact event codes and the small result
container returned by :func:`hftbook.replay`.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any, Optional, Sequence

TOP_N = 10
N_FEATURES = 46

# Output column indices (row-major matrix with N_FEATURES float64 columns).
BID_PX0 = 0
BID_SZ0 = 10
ASK_PX0 = 20
ASK_SZ0 = 30
IMB_TOP10 = 40
MICROPRICE = 41
MID_PRICE = 42
SPREAD = 43
IMB_BEST = 44
VWAP = 45

FEATURE_NAMES = [
    *(f"bid_price_{i + 1}" for i in range(TOP_N)),
    *(f"bid_size_{i + 1}" for i in range(TOP_N)),
    *(f"ask_price_{i + 1}" for i in range(TOP_N)),
    *(f"ask_size_{i + 1}" for i in range(TOP_N)),
    "imbalance_top10",
    "microprice",
    "mid_price",
    "spread",
    "imbalance_best",
    "vwap_cum",
]
assert len(FEATURE_NAMES) == N_FEATURES

# Compact native event codes (must match hftbook/native/hft_core.hpp).
ADD_BID = 1
ADD_ASK = 2
CANCEL_PARTIAL = 3
CANCEL_FULL = 4
TRADE_BUY = 5
TRADE_SELL = 6
MODIFY_BID = 7
MODIFY_ASK = 8

# Engine flag bits.
FLAG_ADD_CROSS_MATCH = 1

DEFAULT_PRICE_SCALE = 10000.0


@dataclass
class EventColumns:
    """Compact columnar event input.

    All five columns are one-dimensional sequences of equal length ``n``.
    For the tight memory path use ``array.array`` with type codes
    ``'B'`` (code), ``'I'`` (oid, uint32), ``'i'`` (price ticks, int32),
    ``'i'`` (qty, int32), ``'i'`` (qty2, int32), or numpy arrays with the
    matching dtypes.  The native layer selects the narrow ABI when every
    value fits, otherwise the 64-bit tick ABI, and the raw-double ABI when
    the price column is floating point.
    """

    codes: Sequence[int]
    oids: Sequence[int]
    prices: Sequence[float]
    qtys: Sequence[int]
    qty2: Sequence[int]
    samples: Optional[Sequence[int]] = None
    price_scale: float = DEFAULT_PRICE_SCALE

    def __post_init__(self) -> None:
        n = len(self.codes)
        for name, col in (
            ("oids", self.oids),
            ("prices", self.prices),
            ("qtys", self.qtys),
            ("qty2", self.qty2),
        ):
            if len(col) != n:
                raise ValueError(f"column {name!r} has length {len(col)} != {n}")


class FeatureMatrix:
    """Continuous feature matrix with named columns.

    ``values`` is a ``numpy.ndarray`` of shape ``(n_samples, 46)`` when
    NumPy is available; otherwise it is a lightweight view over the ctypes
    output buffer.  Use :meth:`get` / indexing ``mat[r, c]`` or
    :meth:`to_list` for dependency-free access.
    """

    __slots__ = ("_array", "_buffer", "n_samples", "n_features", "names")

    def __init__(
        self,
        data: Any,
        n_samples: int,
        names: Sequence[str] = FEATURE_NAMES,
        buffer: Any = None,
    ) -> None:
        self._array = data
        self._buffer = buffer
        self.n_samples = n_samples
        self.n_features = N_FEATURES
        self.names = list(names)

    @property
    def values(self) -> Any:
        """NumPy array when available, else the raw ctypes buffer."""
        return self._array

    def as_numpy(self) -> Any:
        import numpy as np

        if isinstance(self._array, np.ndarray):
            return self._array
        return np.frombuffer(self._buffer, dtype=np.float64).reshape(
            self.n_samples, self.n_features
        )

    def get(self, row: int, col: int) -> float:
        if hasattr(self._array, "shape"):
            return float(self._array[row, col])
        return float(self._array[row * self.n_features + col])

    def __getitem__(self, key: Any) -> Any:
        if isinstance(key, tuple) and len(key) == 2:
            row, col = key
            return self.get(int(row), int(col))
        if hasattr(self._array, "shape"):
            return self._array[key]
        if isinstance(key, int):
            start = key * self.n_features
            return [float(self._array[start + c]) for c in range(self.n_features)]
        raise TypeError(f"unsupported index {key!r}")

    def row(self, row: int) -> list[float]:
        return [self.get(row, c) for c in range(self.n_features)]

    def to_list(self) -> list[list[float]]:
        return [self.row(r) for r in range(self.n_samples)]

    # Convenience views (only materialise when NumPy is present).
    @property
    def bid_prices(self) -> Any:
        return self._slice(BID_PX0, TOP_N)

    @property
    def bid_sizes(self) -> Any:
        return self._slice(BID_SZ0, TOP_N)

    @property
    def ask_prices(self) -> Any:
        return self._slice(ASK_PX0, TOP_N)

    @property
    def ask_sizes(self) -> Any:
        return self._slice(ASK_SZ0, TOP_N)

    @property
    def imbalance_top10(self) -> Any:
        return self._column(IMB_TOP10)

    @property
    def microprice(self) -> Any:
        return self._column(MICROPRICE)

    @property
    def vwap(self) -> Any:
        return self._column(VWAP)

    def _slice(self, start: int, count: int) -> Any:
        if hasattr(self._array, "shape"):
            return self._array[:, start : start + count]
        return [[self.get(r, start + k) for k in range(count)]
                for r in range(self.n_samples)]

    def _column(self, col: int) -> Any:
        if hasattr(self._array, "shape"):
            return self._array[:, col]
        return [self.get(r, col) for r in range(self.n_samples)]

    def __repr__(self) -> str:
        return f"FeatureMatrix(rows={self.n_samples}, cols={self.n_features})"
