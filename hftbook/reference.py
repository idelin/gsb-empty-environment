"""Pure-Python reference matcher.

A straightforward, dependency-free implementation of the same contract as the
native core (price-time priority, overflow clamping, unknown-order and
empty-book boundaries).  It is the accuracy oracle used by the verification
scripts and also serves as a readable fallback.  It is intentionally not
optimised for the 10M-event pressure test.
"""

from __future__ import annotations

import heapq
from collections import deque
from typing import Any, Optional, Sequence

from .schema import (
    ASK_PX0,
    ASK_SZ0,
    BID_PX0,
    BID_SZ0,
    CANCEL_FULL,
    CANCEL_PARTIAL,
    DEFAULT_PRICE_SCALE,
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
    ADD_ASK,
    ADD_BID,
)
from .events import coerce_events


class _Order:
    __slots__ = ("oid", "side", "price", "remaining")

    def __init__(self, oid: int, side: int, price: float, remaining: int):
        self.oid = oid
        self.side = side  # 0 bid, 1 ask
        self.price = price
        self.remaining = remaining


class _Level:
    __slots__ = ("size", "queue")

    def __init__(self) -> None:
        self.size = 0
        self.queue: deque[int] = deque()  # order ids in FIFO order


class ReferenceEngine:
    def __init__(self, price_scale: float = DEFAULT_PRICE_SCALE,
                 cross_match: bool = True, float_price: bool = False):
        self.scale = price_scale if price_scale > 0 else 1.0
        self.cross_match = cross_match
        self.float_price = float_price
        self.books = ({}, {})  # side -> price -> _Level
        self.orders: dict[int, _Order] = {}
        self.bid_heap: list[float] = []  # negative prices (max-heap)
        self.ask_heap: list[float] = []  # raw prices (min-heap)
        self.notional = 0.0 if float_price else 0
        self.volume = 0

    # -- helpers -----------------------------------------------------------
    def _book(self, side: int) -> dict:
        return self.books[side]

    def _push_level(self, side: int, price: float) -> None:
        if side == 0:
            heapq.heappush(self.bid_heap, -price)
        else:
            heapq.heappush(self.ask_heap, price)

    def best_price(self, side: int) -> Optional[float]:
        heap = self.bid_heap if side == 0 else self.ask_heap
        book = self.books[side]
        while heap:
            price = -heap[0] if side == 0 else heap[0]
            level = book.get(price)
            if level is not None and level.size > 0:
                return price
            heapq.heappop(heap)
        return None

    @staticmethod
    def _crosses(target_side: int, level_price: float, limit: float) -> bool:
        if target_side == 1:  # buy aggressor consumes asks
            return level_price <= limit
        return level_price >= limit  # sell aggressor consumes bids

    def _to_output_price(self, price: float) -> float:
        return float(price) if self.float_price else float(price) / self.scale

    def _record_fill(self, level_price: float, filled: int) -> None:
        if filled <= 0:
            return
        self.volume += filled
        if self.float_price:
            self.notional += level_price * filled
        else:
            self.notional += int(level_price) * filled

    def _destroy_order(self, order: _Order) -> None:
        book = self.books[order.side]
        level = book.get(order.price)
        if level is not None:
            level.size -= order.remaining
            try:
                level.queue.remove(order.oid)
            except ValueError:
                pass
            if level.size == 0:
                del book[order.price]
        self.orders.pop(order.oid, None)

    # -- operations --------------------------------------------------------
    def submit(self, side: int, oid: int, price: float, qty: int) -> None:
        if qty <= 0:
            return
        existing = self.orders.get(oid)
        if existing is not None:
            self._destroy_order(existing)
        if self.cross_match:
            opposite = side ^ 1
            best = self.best_price(opposite)
            if best is not None and self._crosses(opposite, best, price):
                qty = self.match(opposite, price, qty)
        if qty <= 0:
            return
        order = _Order(oid, side, price, qty)
        self.orders[oid] = order
        book = self.books[side]
        level = book.get(price)
        if level is None:
            level = _Level()
            book[price] = level
            self._push_level(side, price)
        level.size += qty
        level.queue.append(oid)

    def match(self, target_side: int, limit: float, qty: int) -> int:
        book = self.books[target_side]
        while qty > 0:
            best = self.best_price(target_side)
            if best is None or not self._crosses(target_side, best, limit):
                break
            level = book[best]
            take = min(qty, level.size)
            need = take
            while need > 0 and level.queue:
                oid = level.queue[0]
                order = self.orders[oid]
                fill = min(order.remaining, need)
                order.remaining -= fill
                level.size -= fill
                need -= fill
                qty -= fill
                self._record_fill(best, fill)
                if order.remaining == 0:
                    level.queue.popleft()
                    self.orders.pop(oid, None)
            if level.size == 0:
                del book[best]
        return qty

    def cancel(self, oid: int, cancel_qty: int, full: bool) -> None:
        order = self.orders.get(oid)
        if order is None:
            return  # unknown order id: ignore
        if full or cancel_qty >= order.remaining:
            remove = order.remaining
        else:
            remove = cancel_qty if cancel_qty > 0 else 0
        if remove <= 0:
            return
        order.remaining -= remove
        level = self.books[order.side][order.price]
        level.size -= remove
        if order.remaining == 0:
            self._destroy_order(order)

    def modify(self, new_side: int, oid: int, price: float, qty: int) -> None:
        order = self.orders.get(oid)
        if order is None:
            return  # unknown modify: ignore
        self._destroy_order(order)
        if qty > 0:
            self.submit(new_side, oid, price, qty)

    def handle(self, code: int, oid: int, price: float, qty: int,
               q2: int) -> None:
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

    # -- features -----------------------------------------------------------
    def snapshot(self) -> list[float]:
        row = [0.0] * N_FEATURES
        bid_prices = sorted(self.books[0].keys(), reverse=True)[:TOP_N]
        ask_prices = sorted(self.books[1].keys())[:TOP_N]
        bid_sizes = [float(self.books[0][p].size) for p in bid_prices]
        ask_sizes = [float(self.books[1][p].size) for p in ask_prices]
        bid_px = [self._to_output_price(p) for p in bid_prices]
        ask_px = [self._to_output_price(p) for p in ask_prices]

        for i in range(TOP_N):
            row[BID_PX0 + i] = bid_px[i] if i < len(bid_px) else 0.0
            row[BID_SZ0 + i] = bid_sizes[i] if i < len(bid_sizes) else 0.0
            row[ASK_PX0 + i] = ask_px[i] if i < len(ask_px) else 0.0
            row[ASK_SZ0 + i] = ask_sizes[i] if i < len(ask_sizes) else 0.0

        bid_sum = sum(bid_sizes)
        ask_sum = sum(ask_sizes)
        top_den = bid_sum + ask_sum
        row[IMB_TOP10] = (bid_sum - ask_sum) / top_den if top_den > 0 else 0.0

        has_bid = bool(bid_px)
        has_ask = bool(ask_px)
        bp = bid_px[0] if has_bid else 0.0
        ap = ask_px[0] if has_ask else 0.0
        bq = bid_sizes[0] if has_bid else 0.0
        aq = ask_sizes[0] if has_ask else 0.0
        micro_den = bq + aq
        if has_bid and has_ask and micro_den > 0:
            row[MICROPRICE] = (bp * aq + ap * bq) / micro_den
        else:
            row[MICROPRICE] = bp if has_bid else (ap if has_ask else 0.0)

        if has_bid and has_ask:
            row[MID_PRICE] = (bp + ap) * 0.5
            row[SPREAD] = ap - bp
        else:
            row[MID_PRICE] = bp if has_bid else (ap if has_ask else 0.0)
            row[SPREAD] = 0.0

        best_den = bq + aq
        row[IMB_BEST] = (bq - aq) / best_den if best_den > 0 else 0.0

        if self.volume != 0:
            if self.float_price:
                row[VWAP] = self.notional / self.volume
            else:
                row[VWAP] = (self.notional / self.volume) / self.scale
        else:
            row[VWAP] = 0.0
        return row


def reference_columns(
    codes: Sequence[Any],
    oids: Sequence[Any],
    prices: Sequence[Any],
    qtys: Sequence[Any],
    qty2: Sequence[Any],
    samples: Sequence[int],
    price_scale: float = DEFAULT_PRICE_SCALE,
    cross_match: bool = True,
    float_price: bool = False,
) -> list[list[float]]:
    engine = ReferenceEngine(price_scale, cross_match, float_price)
    rows: list[list[float]] = []
    cursor = 0
    sample_set = samples
    for i in range(len(codes)):
        engine.handle(
            int(codes[i]),
            int(oids[i]),
            float(prices[i]) if float_price else int(prices[i]),
            int(qtys[i]),
            int(qty2[i]),
        )
        while cursor < len(sample_set) and int(sample_set[cursor]) == i:
            rows.append(engine.snapshot())
            cursor += 1
    return rows


def replay_reference(
    events: Any = None,
    sample_indices: Optional[Sequence[int]] = None,
    *,
    price_scale: float = DEFAULT_PRICE_SCALE,
    cross_match: bool = True,
    **columns: Any,
) -> list[list[float]]:
    """Run the pure-Python reference on the same flexible inputs as replay."""
    ci = coerce_events(
        events,
        codes=columns.get("codes"),
        oids=columns.get("oids"),
        prices=columns.get("prices"),
        qtys=columns.get("qtys"),
        qty2=columns.get("qty2"),
        price_scale=price_scale,
        cross_match=cross_match,
    )
    if sample_indices is None:
        raise ValueError("sample_indices is required for the reference replay")
    samples = sorted(int(i) for i in sample_indices)
    return reference_columns(
        ci.codes, ci.oids, ci.prices, ci.qtys, ci.qty2, samples,
        price_scale=ci.price_scale, cross_match=cross_match,
        float_price=ci.variant == "f64",
    )
