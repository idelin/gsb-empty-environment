"""Deterministic compact event generator for verification and benchmarks.

Produces the tight canonical column layout (``array.array`` columns:
``B/I/i/i/i``) that feeds the narrow native ABI with zero copies.  The event
mix covers adds, partial/full cancels, aggressive trades and price
modifications, plus injected unknown cancels and crossing anomalies.

The generator keeps only a compact pool of issued order ids (no per-order
Python object bookkeeping) so a 10M-day stream stays well within the memory
budget; cancels may reference already-dead ids, which exercises the
unknown-order boundary exactly like the reference engine expects.
"""

from __future__ import annotations

import array
from typing import Optional

from .schema import (
    ADD_ASK,
    ADD_BID,
    CANCEL_FULL,
    CANCEL_PARTIAL,
    MODIFY_ASK,
    MODIFY_BID,
    TRADE_BUY,
    TRADE_SELL,
    EventColumns,
    DEFAULT_PRICE_SCALE,
)

_U64_MASK = (1 << 64) - 1
_U32_MASK = 0xFFFFFFFF


class Rng:
    __slots__ = ("state",)

    def __init__(self, seed: int = 0x9E3779B97F4A7C15):
        self.state = seed & _U64_MASK or 1

    def u64(self) -> int:
        x = self.state
        x ^= (x << 13) & _U64_MASK
        x &= _U64_MASK
        x ^= x >> 7
        x ^= (x << 17) & _U64_MASK
        x &= _U64_MASK
        self.state = x
        return x

    def below(self, bound: int) -> int:
        return self.u64() % bound

    def range(self, lo: int, hi: int) -> int:
        if hi <= lo:
            return lo
        return lo + self.u64() % (hi - lo + 1)


class _Builder:
    """Append-only builder used by the small handcrafted scenario."""

    __slots__ = ("code", "oid", "price", "qty", "qty2")

    def __init__(self) -> None:
        self.code = array.array("B")
        self.oid = array.array("I")
        self.price = array.array("i")
        self.qty = array.array("i")
        self.qty2 = array.array("i")

    def push(self, code: int, oid: int, price: int, qty: int,
             qty2: int = 0) -> None:
        self.code.append(code)
        self.oid.append(oid & _U32_MASK)
        self.price.append(price)
        self.qty.append(qty)
        self.qty2.append(qty2)

    def columns(self, samples: Optional[array.array] = None,
                price_scale: float = DEFAULT_PRICE_SCALE) -> EventColumns:
        return EventColumns(
            codes=self.code,
            oids=self.oid,
            prices=self.price,
            qtys=self.qty,
            qty2=self.qty2,
            samples=samples,
            price_scale=price_scale,
        )


class _FixedBuilder:
    """Preallocated column builder with index filling (no realloc churn)."""

    __slots__ = ("n", "pos", "code", "oid", "price", "qty", "qty2")

    def __init__(self, n: int) -> None:
        self.n = n
        self.pos = 0
        self.code = array.array("B", [0]) * n
        self.oid = array.array("I", [0]) * n
        self.price = array.array("i", [0]) * n
        self.qty = array.array("i", [0]) * n
        self.qty2 = array.array("i", [0]) * n

    def push(self, code: int, oid: int, price: int, qty: int,
             qty2: int = 0) -> None:
        i = self.pos
        self.pos = i + 1
        self.code[i] = code
        self.oid[i] = oid & _U32_MASK
        self.price[i] = price
        self.qty[i] = qty
        self.qty2[i] = qty2

    def columns(self, samples: Optional[array.array] = None,
                price_scale: float = DEFAULT_PRICE_SCALE) -> EventColumns:
        if self.pos != self.n:
            raise RuntimeError(f"filled {self.pos} of {self.n} events")
        return EventColumns(
            codes=self.code,
            oids=self.oid,
            prices=self.price,
            qtys=self.qty,
            qty2=self.qty2,
            samples=samples,
            price_scale=price_scale,
        )


def edge_scenario(price_scale: float = DEFAULT_PRICE_SCALE) -> EventColumns:
    """The 25-event handcrafted scenario covering every boundary rule."""
    b = _Builder()
    b.push(ADD_BID, 1, 1_000_000, 100)
    b.push(ADD_BID, 2, 1_000_000, 200)
    b.push(ADD_BID, 3, 999_990, 50)
    b.push(ADD_ASK, 4, 1_000_010, 150)
    b.push(ADD_ASK, 5, 1_000_010, 50)
    b.push(ADD_ASK, 6, 1_000_020, 70)
    b.push(CANCEL_PARTIAL, 1, 0, 0, 40)
    b.push(CANCEL_PARTIAL, 2, 0, 0, 99_999)
    b.push(CANCEL_FULL, 999_999, 0, 0, 0)
    b.push(CANCEL_FULL, 4, 0, 0, 0)
    b.push(TRADE_BUY, 0, 1_000_010, 120)
    b.push(ADD_BID, 7, 1_000_020, 300)
    b.push(ADD_ASK, 8, 1_000_015, 100)
    b.push(MODIFY_BID, 7, 1_000_005, 80)
    b.push(CANCEL_FULL, 7, 0, 0, 0)
    b.push(TRADE_SELL, 0, 1_000_000, 50)
    b.push(MODIFY_BID, 888_888, 1_000_000, 10)
    b.push(ADD_BID, 9, 1_000_000, 25)
    b.push(ADD_BID, 10, 1_000_000, 35)
    b.push(CANCEL_PARTIAL, 9, 0, 0, 25)
    b.push(CANCEL_FULL, 1, 0, 0, 0)
    b.push(CANCEL_FULL, 3, 0, 0, 0)
    b.push(CANCEL_FULL, 10, 0, 0, 0)
    b.push(CANCEL_FULL, 424_242, 0, 0, 0)
    b.push(TRADE_BUY, 0, 1_000_000, 999)
    samples = array.array("q", range(len(b.code)))
    return b.columns(samples, price_scale)


def generate_events(
    n_events: int = 10_000_000,
    n_samples: int = 2000,
    seed: int = 0x5EED1234ABCDEF01,
    price_scale: float = DEFAULT_PRICE_SCALE,
    inject_edges: bool = True,
) -> EventColumns:
    """Generate a deterministic realistic day of compact event columns."""
    b = _FixedBuilder(n_events)
    rng = Rng(seed)
    mid0 = 1_000_000
    mid = mid0
    next_id = 1
    # Compact pool of ids issued by add/modify events (uint32).
    id_pool = array.array("I")

    def pooled_id() -> int:
        if id_pool:
            return id_pool[rng.below(len(id_pool))]
        return next_id + rng.below(100_000)

    edge_count = 0
    if inject_edges:
        for oid, code, px, qty in (
            (1, ADD_BID, mid - 10, 100),
            (2, ADD_BID, mid - 10, 200),
            (3, ADD_ASK, mid + 10, 150),
            (4, ADD_ASK, mid + 10, 50),
            (5, ADD_BID, mid + 20, 300),
        ):
            b.push(code, oid, px, qty)
            id_pool.append(oid)
        b.push(CANCEL_PARTIAL, 1, 0, 0, 40)
        b.push(CANCEL_PARTIAL, 2, 0, 0, 99_999)
        b.push(CANCEL_FULL, 999_999, 0, 0, 0)
        b.push(CANCEL_FULL, 3, 0, 0, 0)
        b.push(TRADE_BUY, 0, mid + 10, 120)
        b.push(ADD_ASK, next_id, mid + 15, 100)
        id_pool.append(next_id)
        next_id += 1
        b.push(MODIFY_BID, 5, mid + 5, 80)
        b.push(CANCEL_FULL, 5, 0, 0, 0)
        b.push(TRADE_SELL, 0, mid, 50)
        b.push(MODIFY_BID, 888_888, mid, 10)
        b.push(ADD_BID, 9, mid, 25)
        id_pool.append(9)
        b.push(ADD_BID, 10, mid, 35)
        id_pool.append(10)
        b.push(CANCEL_PARTIAL, 9, 0, 0, 25)
        edge_count = b.pos

    for _ in range(edge_count, n_events):
        mid += rng.range(-3, 3)
        if mid < mid0 - 600:
            mid = mid0 - 600
        elif mid > mid0 + 600:
            mid = mid0 + 600

        roll = rng.below(100)
        if roll < 42:
            side = rng.below(2)
            px = mid + rng.range(-350, 350)
            qty = 100 * (1 + rng.below(60))
            oid = next_id
            next_id += 1
            code = ADD_BID if side == 0 else ADD_ASK
            if rng.below(100) < 3:
                px = mid + rng.range(1, 40) if side == 0 else mid - rng.range(1, 40)
            b.push(code, oid, px, qty)
            id_pool.append(oid)
        elif roll < 62:
            oid = pooled_id()
            requested = 100 * (1 + rng.below(25))
            if rng.below(100) < 15:
                requested = 1_000_000
            b.push(CANCEL_PARTIAL, oid, 0, 0, requested)
        elif roll < 74:
            if rng.below(100) < 12:
                b.push(CANCEL_FULL, next_id + 1_000_000 + rng.below(100_000), 0, 0, 0)
            else:
                b.push(CANCEL_FULL, pooled_id(), 0, 0, 0)
        elif roll < 90:
            buy = rng.below(2)
            px = mid + rng.range(-60, 60)
            qty = 100 * (1 + rng.below(220))
            if rng.below(100) < 5:
                qty = 50_000_000
            b.push(TRADE_BUY if buy else TRADE_SELL, 0, px, qty)
        else:
            oid = pooled_id()
            side = rng.below(2)
            new_px = mid + rng.range(-120, 120)
            new_q = 100 * (1 + rng.below(45))
            b.push(MODIFY_BID if side == 0 else MODIFY_ASK, oid, new_px, new_q)
            id_pool.append(oid)

    samples = array.array("q")
    if n_samples <= 1:
        samples.append(n_events - 1)
    else:
        for s in range(n_samples):
            samples.append((s * (n_events - 1)) // (n_samples - 1))
    return b.columns(samples, price_scale)
