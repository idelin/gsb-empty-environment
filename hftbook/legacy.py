"""Legacy-style pure-Python baseline (object pool + ordered price lists).

This mirrors the pre-existing research replay implementation described in the
task brief: pooled order objects, dict/OrderedDict price levels and sorted
price lists maintained with ``bisect``.  It is correct but deliberately
allocation-heavy and O(levels) on price-list maintenance, so a full 10M-day
run takes tens of seconds.  It exists only as the speedup reference for
:mod:`hftbook.bench`; the accuracy oracle is :mod:`hftbook.reference`.
"""

from __future__ import annotations

from collections import OrderedDict
from typing import Any, Sequence

from .schema import (
    ADD_ASK,
    ADD_BID,
    ASK_PX0,
    ASK_SZ0,
    BID_PX0,
    BID_SZ0,
    CANCEL_FULL,
    CANCEL_PARTIAL,
    IMB_BEST,
    IMB_TOP10,
    MICROPRICE,
    MID_PRICE,
    MODIFY_ASK,
    MODIFY_BID,
    N_FEATURES,
    SPREAD,
    TOP_N,
    TRADE_BUY,
    TRADE_SELL,
    VWAP,
)


class PooledOrder:
    __slots__ = ("oid", "side", "price", "remaining", "active")

    def __init__(self) -> None:
        self.active = False

    def reset(self, oid: int, side: int, price: int, remaining: int) -> None:
        self.oid = oid
        self.side = side
        self.price = price
        self.remaining = remaining
        self.active = True


class LegacyLevel:
    __slots__ = ("size", "queue")

    def __init__(self) -> None:
        self.size = 0
        self.queue: list[PooledOrder] = []


class LegacyReplay:
    def __init__(self, price_scale: float = 10000.0, cross_match: bool = True):
        self.scale = price_scale
        self.cross_match = cross_match
        self.books: tuple[OrderedDict, OrderedDict] = (OrderedDict(), OrderedDict())
        self.orders: dict[int, PooledOrder] = {}
        self.pool: list[PooledOrder] = []
        self.notional = 0
        self.volume = 0

    def acquire(self, oid, side, price, qty) -> PooledOrder:
        order = self.pool.pop() if self.pool else PooledOrder()
        order.reset(oid, side, price, qty)
        return order

    def release(self, order: PooledOrder) -> None:
        order.active = False
        self.pool.append(order)

    def _add_level(self, side: int, price: int) -> LegacyLevel:
        level = LegacyLevel()
        self.books[side][price] = level
        return level

    def _remove_level(self, side: int, price: int) -> None:
        del self.books[side][price]

    def best(self, side: int):
        # Naive ordered-dict style: scan all live price keys for the best.
        book = self.books[side]
        if not book:
            return None
        return max(book) if side == 0 else min(book)

    def _crosses(self, target_side: int, level_price: int, limit: int) -> bool:
        return level_price <= limit if target_side == 1 else level_price >= limit

    def _record(self, price: int, filled: int) -> None:
        self.volume += filled
        self.notional += price * filled

    def _destroy(self, order: PooledOrder) -> None:
        book = self.books[order.side]
        level = book.get(order.price)
        if level is not None:
            level.size -= order.remaining
            try:
                level.queue.remove(order)
            except ValueError:
                pass
            if level.size == 0:
                self._remove_level(order.side, order.price)
        self.orders.pop(order.oid, None)
        self.release(order)

    def submit(self, side: int, oid: int, price: int, qty: int) -> None:
        if qty <= 0:
            return
        old = self.orders.get(oid)
        if old is not None:
            self._destroy(old)
        if self.cross_match:
            opposite = side ^ 1
            best = self.best(opposite)
            if best is not None and self._crosses(opposite, best, price):
                qty = self.match(opposite, price, qty)
        if qty <= 0:
            return
        order = self.acquire(oid, side, price, qty)
        self.orders[oid] = order
        level = self.books[side].get(price)
        if level is None:
            level = self._add_level(side, price)
        level.size += qty
        level.queue.append(order)

    def match(self, target_side: int, limit: int, qty: int) -> int:
        while qty > 0:
            best = self.best(target_side)
            if best is None or not self._crosses(target_side, best, limit):
                break
            level = self.books[target_side][best]
            take = min(qty, level.size)
            need = take
            while need > 0 and level.queue:
                order = level.queue[0]
                fill = min(order.remaining, need)
                order.remaining -= fill
                level.size -= fill
                need -= fill
                qty -= fill
                self._record(best, fill)
                if order.remaining == 0:
                    level.queue.pop(0)
                    self.orders.pop(order.oid, None)
                    self.release(order)
            if level.size == 0:
                self._remove_level(target_side, best)
        return qty

    def cancel(self, oid: int, cancel_qty: int, full: bool) -> None:
        order = self.orders.get(oid)
        if order is None:
            return
        remove = order.remaining if (full or cancel_qty >= order.remaining) else max(0, cancel_qty)
        if remove <= 0:
            return
        order.remaining -= remove
        level = self.books[order.side][order.price]
        level.size -= remove
        if order.remaining == 0:
            self._destroy(order)

    def modify(self, side: int, oid: int, price: int, qty: int) -> None:
        order = self.orders.get(oid)
        if order is None:
            return
        self._destroy(order)
        if qty > 0:
            self.submit(side, oid, price, qty)

    def handle(self, code: int, oid: int, price: int, qty: int, q2: int) -> None:
        if code == ADD_BID:
            self.submit(0, oid, price, qty)
        elif code == ADD_ASK:
            self.submit(1, oid, price, qty)
        elif code == CANCEL_PARTIAL:
            self.cancel(oid, q2, False)
        elif code == CANCEL_FULL:
            self.cancel(oid, 0, True)
        elif code == TRADE_BUY:
            if qty > 0:
                self.match(1, price, qty)
        elif code == TRADE_SELL:
            if qty > 0:
                self.match(0, price, qty)
        elif code == MODIFY_BID:
            self.modify(0, oid, price, qty)
        elif code == MODIFY_ASK:
            self.modify(1, oid, price, qty)

    def snapshot(self) -> list[float]:
        row = [0.0] * N_FEATURES
        # Full sort of every live level, then keep the top ten.
        bid_prices = sorted(self.books[0].keys(), reverse=True)[:TOP_N]
        ask_prices = sorted(self.books[1].keys())[:TOP_N]
        bid_sizes = [float(self.books[0][p].size) for p in bid_prices]
        ask_sizes = [float(self.books[1][p].size) for p in ask_prices]
        bid_px = [p / self.scale for p in bid_prices]
        ask_px = [p / self.scale for p in ask_prices]
        for i in range(TOP_N):
            row[BID_PX0 + i] = bid_px[i] if i < len(bid_px) else 0.0
            row[BID_SZ0 + i] = bid_sizes[i] if i < len(bid_sizes) else 0.0
            row[ASK_PX0 + i] = ask_px[i] if i < len(ask_px) else 0.0
            row[ASK_SZ0 + i] = ask_sizes[i] if i < len(ask_sizes) else 0.0
        bid_sum = sum(bid_sizes)
        ask_sum = sum(ask_sizes)
        den = bid_sum + ask_sum
        row[IMB_TOP10] = (bid_sum - ask_sum) / den if den > 0 else 0.0
        has_b, has_a = bool(bid_px), bool(ask_px)
        bp = bid_px[0] if has_b else 0.0
        ap = ask_px[0] if has_a else 0.0
        bq = bid_sizes[0] if has_b else 0.0
        aq = ask_sizes[0] if has_a else 0.0
        if has_b and has_a and bq + aq > 0:
            row[MICROPRICE] = (bp * aq + ap * bq) / (bq + aq)
        else:
            row[MICROPRICE] = bp if has_b else (ap if has_a else 0.0)
        row[MID_PRICE] = (bp + ap) * 0.5 if has_b and has_a else (bp if has_b else ap)
        row[SPREAD] = ap - bp if has_b and has_a else 0.0
        bd = bq + aq
        row[IMB_BEST] = (bq - aq) / bd if bd > 0 else 0.0
        row[VWAP] = (self.notional / self.volume / self.scale) if self.volume else 0.0
        return row


def replay_legacy(codes: Sequence[Any], oids: Sequence[Any],
                  prices: Sequence[Any], qtys: Sequence[Any],
                  qty2: Sequence[Any], samples: Sequence[int],
                  price_scale: float = 10000.0,
                  cross_match: bool = True) -> list[list[float]]:
    engine = LegacyReplay(price_scale, cross_match)
    rows: list[list[float]] = []
    cursor = 0
    for i in range(len(codes)):
        engine.handle(int(codes[i]), int(oids[i]), int(prices[i]),
                      int(qtys[i]), int(qty2[i]))
        while cursor < len(samples) and int(samples[cursor]) == i:
            rows.append(engine.snapshot())
            cursor += 1
    return rows
