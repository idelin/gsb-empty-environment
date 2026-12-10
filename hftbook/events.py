"""Normalise the many plausible event-array layouts into canonical columns.

The performance-critical path uses five compact column arrays with the
canonical dtypes produced by :func:`hftbook.synthetic.generate_events`
(``uint8`` codes, ``uint32`` order ids, ``int32`` ticks/quantities).  The
normaliser additionally accepts dictionaries of arrays, NumPy structured
arrays and ``EventColumns`` with common field-name aliases and human-readable
event/side labels.
"""

from __future__ import annotations

import array as _array
from dataclasses import dataclass
from typing import Any, Optional, Sequence

from .schema import (
    ADD_ASK,
    ADD_BID,
    CANCEL_FULL,
    CANCEL_PARTIAL,
    DEFAULT_PRICE_SCALE,
    MODIFY_ASK,
    MODIFY_BID,
    TRADE_BUY,
    TRADE_SELL,
    EventColumns,
)


@dataclass
class CanonicalInput:
    variant: str  # "narrow" | "ticks64" | "f64"
    codes: Any
    oids: Any
    prices: Any
    qtys: Any
    qty2: Any
    price_scale: float
    flags: int


CODE_KEYS = (
    "code", "codes", "type", "event_type", "etype", "event", "kind",
    "action", "cmd", "op", "event_kind", "msg_type",
)
OID_KEYS = (
    "oid", "order_id", "orderid", "order_ids", "order_no", "ord_id",
    "id", "client_order_id", "orderid_str", "seq_order",
)
PRICE_KEYS = (
    "price", "prices", "px", "p", "limit_price", "order_price",
    "trade_price", "price_tick", "tick_price", "update_price",
)
QTY_KEYS = (
    "qty", "quantity", "volume", "vol", "size", "amount", "shares",
    "q", "order_qty", "trade_qty",
)
Q2_KEYS = (
    "qty2", "cancel_qty", "cancel_volume", "cancel_quantity",
    "cancel_size", "cancel_amount", "delta_qty", "qty_cancel",
    "cancel_vol", "mod_qty", "new_qty",
)
SIDE_KEYS = (
    "side", "direction", "dir", "bs", "buy_sell", "side_flag",
    "bid_ask", "direction_flag",
)

_ADD_WORDS = {"add", "new", "insert", "submit", "place", "new_order",
              "add_order", "新增", "新委托", "新增委托", "下单", "报单"}
_PARTIAL_WORDS = {"partial_cancel", "partial", "cancel_partial", "pc",
                  "partialcancel", "部分撤单", "部分撤销", "部撤"}
_FULL_WORDS = {"full_cancel", "cancel_full", "fc", "cancel_all",
               "all_cancel", "fullcancel", "全部撤单", "全部撤销", "全撤"}
_CANCEL_WORDS = {"cancel", "cxl", "撤单", "撤销", "取消"}
_TRADE_WORDS = {"trade", "fill", "execution", "exec", "deal", "transaction",
                "aggressive_trade", "主动成交", "成交", "逐笔成交", "撮合"}
_MODIFY_WORDS = {"modify", "mod", "update", "amend", "change", "price_modify",
                 "modify_order", "价格修改", "修改", "改单", "更新"}
_BID_WORDS = {"bid", "buy", "b", "bid_side", "long", "买", "买入", "买方",
              "bidmp"}
_ASK_WORDS = {"ask", "sell", "s", "offer", "ask_side", "short", "卖",
              "卖出", "卖方", "askmp"}


def _norm_word(value: Any) -> str:
    if isinstance(value, (bytes, bytearray)):
        value = bytes(value).decode("utf-8", "ignore")
    return str(value).strip().lower().replace(" ", "_").replace("-", "_")


def _side_is_bid(side: Any) -> Optional[bool]:
    """Return True for bid, False for ask, None when unknown."""
    if side is None:
        return None
    if isinstance(side, bool):
        return None
    if isinstance(side, (int, float)):
        value = int(side)
        if value == 1:
            return True
        if value in (-1, 2):
            return False
        return None
    word = _norm_word(side)
    if word in _BID_WORDS or word in ("1", "+1", "b", "buy"):
        return True
    if word in _ASK_WORDS or word in ("-1", "2", "s", "sell"):
        return False
    return None


def classify_code(type_value: Any, side_value: Any = None,
                  q2_value: Any = 0) -> int:
    """Map a public event type/side pair to a canonical native code."""
    if isinstance(type_value, bool):
        raise ValueError("boolean event type is not supported")
    if isinstance(type_value, (int, float)) and not isinstance(type_value, str):
        code = int(type_value)
        if code in (ADD_BID, ADD_ASK, CANCEL_PARTIAL, CANCEL_FULL,
                    TRADE_BUY, TRADE_SELL, MODIFY_BID, MODIFY_ASK):
            return code
        raise ValueError(f"unknown numeric event code {code}")

    word = _norm_word(type_value)
    if word in (str(ADD_BID), "add_bid"):
        return ADD_BID
    if word in (str(ADD_ASK), "add_ask"):
        return ADD_ASK
    if word in (str(CANCEL_PARTIAL),):
        return CANCEL_PARTIAL
    if word in (str(CANCEL_FULL),):
        return CANCEL_FULL
    if word in (str(TRADE_BUY), "trade_buy"):
        return TRADE_BUY
    if word in (str(TRADE_SELL), "trade_sell"):
        return TRADE_SELL
    if word in (str(MODIFY_BID), "modify_bid"):
        return MODIFY_BID
    if word in (str(MODIFY_ASK), "modify_ask"):
        return MODIFY_ASK

    if word in _PARTIAL_WORDS:
        return CANCEL_PARTIAL
    if word in _FULL_WORDS:
        return CANCEL_FULL
    if word in _CANCEL_WORDS:
        try:
            if q2_value is not None and int(q2_value) > 0:
                return CANCEL_PARTIAL
        except (TypeError, ValueError):
            pass
        return CANCEL_FULL

    is_bid = _side_is_bid(side_value)
    if word in _ADD_WORDS:
        return ADD_BID if is_bid is not False else ADD_ASK
    if word in _TRADE_WORDS:
        # Aggressor side: buy hits the ask book, sell hits the bid book.
        return TRADE_BUY if is_bid is not False else TRADE_SELL
    if word in _MODIFY_WORDS:
        return MODIFY_BID if is_bid is not False else MODIFY_ASK

    raise ValueError(
        f"cannot classify event type {type_value!r}; expected one of the "
        "canonical codes 1..8 or labels such as 'add_bid', 'cancel_partial', "
        "'cancel_full', 'trade_buy', 'modify_ask' (Chinese labels supported)."
    )


def _find_key(mapping: dict, keys: Sequence[str]) -> Optional[str]:
    lower = {str(k).strip().lower(): k for k in mapping.keys()}
    for key in keys:
        if key in lower:
            return lower[key]
    return None


def _try_numpy():
    try:
        import numpy as np

        return np
    except Exception:
        return None


def _columns_from_mapping(mapping: dict) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for field, keys in (
        ("codes", CODE_KEYS),
        ("oids", OID_KEYS),
        ("prices", PRICE_KEYS),
        ("qtys", QTY_KEYS),
        ("qty2", Q2_KEYS),
        ("sides", SIDE_KEYS),
    ):
        key = _find_key(mapping, keys)
        out[field] = mapping[key] if key is not None else None
    return out


def _structured_to_mapping(events: Any) -> dict[str, Any]:
    np = _try_numpy()
    if np is not None and isinstance(events, np.ndarray) and events.dtype.names:
        mapping = {name: events[name] for name in events.dtype.names}
        return _columns_from_mapping(mapping)
    if isinstance(events, dict):
        return _columns_from_mapping(events)
    if isinstance(events, EventColumns):
        return {
            "codes": events.codes,
            "oids": events.oids,
            "prices": events.prices,
            "qtys": events.qtys,
            "qty2": events.qty2,
            "sides": None,
        }
    if isinstance(events, (list, tuple)) and events and isinstance(events[0], dict):
        rows = events
        mapping: dict[str, list] = {}
        for row in rows:
            cols = _columns_from_mapping(row)
            for field, value in cols.items():
                mapping.setdefault(field, []).append(value)
        return mapping
    raise TypeError(
        "events must be an EventColumns, a dict of column arrays, a NumPy "
        "structured array, or a list of event dicts"
    )


def _is_float_column(col: Any) -> bool:
    np = _try_numpy()
    if np is not None and hasattr(col, "dtype"):
        return bool(np.issubdtype(col.dtype, np.floating))
    if isinstance(col, _array.array):
        return col.typecode == "d"
    return False


def _to_uint8_codes(codes: Any, sides: Any, q2: Any) -> Any:
    np = _try_numpy()
    # Numeric canonical codes pass through; label columns are classified.
    if np is not None and hasattr(codes, "dtype") and (
        np.issubdtype(codes.dtype, np.integer) or
        np.issubdtype(codes.dtype, np.bool_)
    ):
        return np.ascontiguousarray(codes, dtype=np.uint8)
    if isinstance(codes, _array.array) and codes.typecode in ("B", "b"):
        return codes
    n = len(codes)
    out = _array.array("B", [0]) * n
    for i, raw in enumerate(codes):
        side = sides[i] if sides is not None else None
        q2v = q2[i] if q2 is not None else 0
        out[i] = classify_code(raw, side, q2v)
    return out


def _narrow_fits(col: Any, kind: str) -> bool:
    np = _try_numpy()
    if np is not None and hasattr(col, "dtype"):
        if not np.issubdtype(col.dtype, np.integer):
            return False
        if kind == "u32":
            return bool(col.min() >= 0 and col.max() <= 0xFFFFFFFF)
        return bool(col.min() >= -0x80000000 and col.max() <= 0x7FFFFFFF)
    if isinstance(col, _array.array):
        return col.typecode in ("I", "i", "H", "h", "B", "b")
    return False


def _convert(col: Any, typecode: str, np_dtype: str) -> Any:
    np = _try_numpy()
    if np is not None and hasattr(col, "dtype"):
        return np.ascontiguousarray(col, dtype=np.dtype(np_dtype))
    if isinstance(col, _array.array) and col.typecode == typecode:
        return col
    return _array.array(typecode, col)


def coerce_events(
    events: Any = None,
    *,
    codes: Any = None,
    oids: Any = None,
    prices: Any = None,
    qtys: Any = None,
    qty2: Any = None,
    price_scale: float = DEFAULT_PRICE_SCALE,
    cross_match: bool = True,
) -> CanonicalInput:
    if codes is not None:
        data = {
            "codes": codes, "oids": oids, "prices": prices,
            "qtys": qtys, "qty2": qty2, "sides": None,
        }
    else:
        if events is None:
            raise ValueError("either events or codes=... must be provided")
        data = _structured_to_mapping(events)

    code_col = data["codes"]
    oid_col = data["oids"]
    price_col = data["prices"]
    qty_col = data["qtys"]
    q2_col = data["qty2"]
    side_col = data.get("sides")

    n = len(code_col)
    if any(col is None for col in (oid_col, price_col, qty_col, q2_col)):
        raise ValueError(
            "events must provide code/type, order id, price, qty and "
            "cancel-qty columns (qty2 may be zero-filled)"
        )
    if q2_col is None:
        q2_col = _array.array("i", [0]) * n

    flags = 1 if cross_match else 0
    code_col = _to_uint8_codes(code_col, side_col, q2_col)

    if _is_float_column(price_col):
        return CanonicalInput(
            variant="f64",
            codes=code_col,
            oids=_convert(oid_col, "Q", "uint64"),
            prices=_convert(price_col, "d", "float64"),
            qtys=_convert(qty_col, "q", "int64"),
            qty2=_convert(q2_col, "q", "int64"),
            price_scale=1.0,
            flags=flags,
        )

    # Integer fixed-point tick prices: try the memory-tight narrow ABI.
    narrow_ok = (
        _narrow_fits(oid_col, "u32")
        and _narrow_fits(price_col, "i32")
        and _narrow_fits(qty_col, "i32")
        and _narrow_fits(q2_col, "i32")
    )
    if narrow_ok:
        try:
            return CanonicalInput(
                variant="narrow",
                codes=code_col,
                oids=_convert(oid_col, "I", "uint32"),
                prices=_convert(price_col, "i", "int32"),
                qtys=_convert(qty_col, "i", "int32"),
                qty2=_convert(q2_col, "i", "int32"),
                price_scale=float(price_scale),
                flags=flags,
            )
        except (OverflowError, ValueError):
            pass

    return CanonicalInput(
        variant="ticks64",
        codes=code_col,
        oids=_convert(oid_col, "Q", "uint64"),
        prices=_convert(price_col, "q", "int64"),
        qtys=_convert(qty_col, "q", "int64"),
        qty2=_convert(q2_col, "q", "int64"),
        price_scale=float(price_scale),
        flags=flags,
    )
