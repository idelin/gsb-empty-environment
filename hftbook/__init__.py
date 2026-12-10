"""hftbook — high-performance native order-book replay for Python hosts.

The package replays compact tick-by-tick event arrays with a C++17 core
(price-time priority, overflow guards, crossed-book / unknown-order /
empty-level handling) and returns a continuous feature matrix containing
top-10 bid/ask prices and sizes plus imbalance and micro-price features.

Quick start::

    from hftbook import replay, generate_events

    events = generate_events(10_000_000, n_samples=2000)
    matrix = replay(events, events.samples)
    print(matrix.bid_prices.shape if hasattr(matrix.bid_prices, "shape")
          else matrix.bid_prices[0])

The native shared library is built automatically on first import if no
prebuilt library is shipped.  Only the Python standard library is required;
NumPy is used automatically for zero-copy arrays and the returned matrix.
"""

from __future__ import annotations

import ctypes
from typing import Any, Optional, Sequence

from .schema import (
    DEFAULT_PRICE_SCALE,
    FEATURE_NAMES,
    N_FEATURES,
    TOP_N,
    EventColumns,
    FeatureMatrix,
)
from .events import CanonicalInput, coerce_events
from .native import load_library, replay_native
from .reference import ReferenceEngine, replay_reference, reference_columns

__version__ = "1.0.0"

__all__ = [
    "replay",
    "replay_reference",
    "reference_columns",
    "ReferenceEngine",
    "generate_events",
    "edge_scenario",
    "FeatureMatrix",
    "EventColumns",
    "CanonicalInput",
    "FEATURE_NAMES",
    "N_FEATURES",
    "TOP_N",
    "DEFAULT_PRICE_SCALE",
    "load_native",
    "build_native",
    "__version__",
]


def load_native() -> ctypes.CDLL:
    """Load (building if necessary) the native replay library."""
    return load_library()


def build_native(verbose: bool = False):
    """Explicitly compile the native library and return its path."""
    from .build_native import build_library

    return build_library(verbose=verbose)


def _normalise_samples(sample_indices: Sequence[int]):
    """Return ``(sorted_int64_buffer, order)`` where order[out]=original row."""
    import array as _array

    values = [int(i) for i in sample_indices]
    if not values:
        return _array.array("q"), []
    order = sorted(range(len(values)), key=lambda k: values[k])
    sorted_values = _array.array("q", (values[k] for k in order))
    return sorted_values, order


def _wrap_output(buf: ctypes.Array, n_samples: int, order: Sequence[int],
                 original_n: int) -> FeatureMatrix:
    needs_reorder = bool(order) and list(order) != list(range(original_n))
    try:
        import numpy as np

        arr = np.ctypeslib.as_array(buf).reshape(n_samples, N_FEATURES)
        if needs_reorder:
            reordered = np.empty_like(arr)
            reordered[np.asarray(order, dtype=np.int64)] = arr
            arr = reordered
        return FeatureMatrix(arr, original_n, buffer=buf)
    except Exception:
        if needs_reorder:
            reordered = (ctypes.c_double * (original_n * N_FEATURES))()
            for out_pos, orig_row in enumerate(order):
                for c in range(N_FEATURES):
                    reordered[orig_row * N_FEATURES + c] = buf[
                        out_pos * N_FEATURES + c
                    ]
            buf = reordered
        return FeatureMatrix(buf, original_n, buffer=buf)


def replay(
    events: Any = None,
    sample_indices: Optional[Sequence[int]] = None,
    *,
    codes: Any = None,
    oids: Any = None,
    prices: Any = None,
    qtys: Any = None,
    qty2: Any = None,
    price_scale: float = DEFAULT_PRICE_SCALE,
    cross_match: bool = True,
) -> FeatureMatrix:
    """Replay events and synchronously emit feature rows at sample points.

    Parameters
    ----------
    events:
        An :class:`EventColumns`, a dict of column arrays, a NumPy structured
        array or a list of event dicts.  Ignored when ``codes`` is supplied.
    sample_indices:
        Event indices (0-based) after which a snapshot is emitted.  The
        snapshot at index ``i`` reflects the book state immediately after
        processing event ``i``.  Indices may be unsorted; rows are returned
        in the requested order.
    codes, oids, prices, qtys, qty2:
        Direct compact column arrays (see :mod:`hftbook.schema`).
    price_scale:
        Divisor turning integer tick prices into price units (default 1e4).
        Ignored for floating-point price columns (raw doubles are used).
    cross_match:
        When True (default), crossing limit adds/modifies are matched
        immediately in price-time priority so the book never stays crossed.
        When False, adds are inserted as pure resting orders and crossed
        states are only guarded during feature extraction.

    Returns
    -------
    FeatureMatrix
        Shape ``(len(sample_indices), 46)``.  Columns 0..39 are the ten
        bid/ask prices and sizes; 40 is top-10 imbalance; 41 micro-price;
        42 mid; 43 spread; 44 best-level imbalance; 45 cumulative VWAP.
    """
    if sample_indices is None:
        raise ValueError("sample_indices is required (event indices to sample)")

    ci: CanonicalInput = coerce_events(
        events,
        codes=codes,
        oids=oids,
        prices=prices,
        qtys=qtys,
        qty2=qty2,
        price_scale=price_scale,
        cross_match=cross_match,
    )

    original_n = len(sample_indices)
    sorted_samples, order = _normalise_samples(sample_indices)
    buf, n_sorted = replay_native(ci, sorted_samples)
    return _wrap_output(buf, n_sorted, order, original_n)


# Convenience re-export of the generator for ``from hftbook import generate_events``.
from .synthetic import edge_scenario, generate_events  # noqa: E402
