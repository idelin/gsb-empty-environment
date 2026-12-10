"""Correctness tests for the hftbook native engine and Python reference.

Runs under pytest or directly with ``python tests/test_engine.py`` (stdlib
only; the native library is built/loaded automatically).
"""

from __future__ import annotations

import array
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

import hftbook  # noqa: E402
from hftbook import (  # noqa: E402
    N_FEATURES,
    edge_scenario,
    generate_events,
    replay,
    replay_reference,
)
from hftbook.schema import (  # noqa: E402
    ADD_BID,
    ADD_ASK,
    CANCEL_FULL,
    CANCEL_PARTIAL,
    MODIFY_ASK,
    MODIFY_BID,
    TRADE_BUY,
    TRADE_SELL,
    EventColumns,
)
from hftbook.events import classify_code  # noqa: E402

TOL = 1e-12


def _diff(mat, ref):
    worst = 0.0
    for r, row in enumerate(ref):
        for c, expected in enumerate(row):
            worst = max(worst, abs(mat.get(r, c) - float(expected)))
    return worst


def test_feature_contract():
    assert N_FEATURES == 46
    assert len(hftbook.FEATURE_NAMES) == N_FEATURES
    assert hftbook.FEATURE_NAMES[0] == "bid_price_1"
    assert hftbook.FEATURE_NAMES[40] == "imbalance_top10"
    assert hftbook.FEATURE_NAMES[41] == "microprice"
    assert hftbook.FEATURE_NAMES[45] == "vwap_cum"


def test_edge_scenario_matches_reference_exactly():
    ev = edge_scenario()
    mat = replay(ev, ev.samples)
    ref = replay_reference(ev, ev.samples)
    assert mat.n_samples == len(ev.samples)
    assert _diff(mat, ref) <= TOL
    # Price-time priority aggregation at row 5.
    assert abs(mat.get(5, 0) - 100.0) < TOL
    assert abs(mat.get(5, 10) - 300.0) < TOL
    assert abs(mat.get(5, 20) - 100.001) < TOL
    assert abs(mat.get(5, 30) - 200.0) < TOL


def test_random_dense_differential():
    ev = generate_events(3000, 3000, seed=4242)
    mat = replay(ev, ev.samples)
    ref = replay_reference(ev, ev.samples)
    assert _diff(mat, ref) <= TOL


def test_unknown_cancel_and_empty_book():
    # Only an unknown cancel and a trade on an empty book: every feature
    # stays zero/finite and the engine does not raise.
    ev = EventColumns(
        codes=array.array("B", [CANCEL_FULL, TRADE_BUY]),
        oids=array.array("I", [123456, 0]),
        prices=array.array("i", [0, 1_000_000]),
        qtys=array.array("i", [0, 100]),
        qty2=array.array("i", [0, 0]),
        samples=array.array("q", [0, 1]),
    )
    mat = replay(ev, ev.samples)
    ref = replay_reference(ev, ev.samples)
    assert _diff(mat, ref) <= TOL
    for c in range(N_FEATURES):
        assert abs(mat.get(1, c)) == 0.0


def test_overflow_cancel_clamped():
    # Add 100, then request cancelling 99999: the order and level vanish and
    # no negative size survives.
    ev = EventColumns(
        codes=array.array("B", [ADD_BID, CANCEL_PARTIAL]),
        oids=array.array("I", [7, 7]),
        prices=array.array("i", [1_000_000, 0]),
        qtys=array.array("i", [100, 0]),
        qty2=array.array("i", [0, 99_999]),
        samples=array.array("q", [0, 1]),
    )
    mat = replay(ev, ev.samples)
    assert mat.get(0, 10) == 100.0
    assert mat.get(1, 10) == 0.0
    assert mat.get(1, 40) == 0.0


def test_price_time_priority_and_trade_sweep():
    # Two orders at the same bid price (time priority), a sell trade sweeps
    # the first order then part of the second.
    codes = [ADD_BID, ADD_BID, TRADE_SELL]
    ev = EventColumns(
        codes=array.array("B", codes),
        oids=array.array("I", [1, 2, 0]),
        prices=array.array("i", [1_000_000, 1_000_000, 1_000_000]),
        qtys=array.array("i", [100, 200, 150]),
        qty2=array.array("i", [0, 0, 0]),
        samples=array.array("q", [2]),
    )
    mat = replay(ev, ev.samples)
    # 150 fills consume order 1 (100) and 50 of order 2 -> level size 150.
    assert mat.get(0, 0) == 100.0
    assert mat.get(0, 10) == 150.0
    # VWAP in price units equals the swept level price.
    assert abs(mat.get(0, 45) - 100.0) < 1e-12


def test_unsorted_samples_reordered():
    ev = edge_scenario()
    unsorted = list(reversed(ev.samples))[:5]
    mat = replay(ev, unsorted)
    assert mat.n_samples == 5
    # Row for the last requested index equals the corresponding sorted row.
    sorted_mat = replay(ev, sorted(unsorted))
    for out_r, original_idx in enumerate(unsorted):
        sorted_pos = sorted(unsorted).index(original_idx)
        for c in range(N_FEATURES):
            assert abs(mat.get(out_r, c) - sorted_mat.get(sorted_pos, c)) < TOL


def test_dict_input_and_label_classification():
    assert classify_code("add_bid") == ADD_BID
    assert classify_code("ADD_ASK") == ADD_ASK
    assert classify_code("部分撤单") == CANCEL_PARTIAL
    assert classify_code("全部撤单") == CANCEL_FULL
    assert classify_code("主动成交", "buy") == TRADE_BUY
    assert classify_code("价格修改", "sell") == MODIFY_ASK
    assert classify_code(MODIFY_BID) == MODIFY_BID

    data = {
        "type": array.array("B", [ADD_BID, ADD_ASK]),
        "order_id": array.array("I", [1, 2]),
        "price": array.array("i", [1_000_000, 1_000_010]),
        "volume": array.array("i", [10, 20]),
        "cancel_volume": array.array("i", [0, 0]),
    }
    mat = replay(data, [1])
    assert mat.get(0, 0) == 100.0
    assert mat.get(0, 20) == 100.001


def test_crossed_add_matches_by_default():
    # Resting ask at 100.010; a crossing bid at 100.020 qty 30 matches 20
    # of the ask and leaves 280 on the bid.
    # NOTE: with price_scale=1e4, tick 1_000_020 -> 100.0020 and the ask
    # tick 1_000_010 -> 100.0010; the crossing touch semantics are unchanged.
    ev = EventColumns(
        codes=array.array("B", [ADD_ASK, ADD_BID]),
        oids=array.array("I", [1, 2]),
        prices=array.array("i", [1_000_010, 1_000_200]),
        qtys=array.array("i", [20, 300]),
        qty2=array.array("i", [0, 0]),
        samples=array.array("q", [1]),
    )
    mat = replay(ev, ev.samples)
    assert abs(mat.get(0, 0) - 100.020) < TOL
    assert abs(mat.get(0, 10) - 280.0) < TOL
    assert mat.get(0, 30) == 0.0


def _run_all():
    tests = [v for k, v in sorted(globals().items())
             if k.startswith("test_") and callable(v)]
    failed = 0
    for test in tests:
        try:
            test()
            print(f"PASS {test.__name__}")
        except Exception as exc:  # noqa: BLE001
            failed += 1
            print(f"FAIL {test.__name__}: {exc!r}")
    print(f"\n{len(tests) - failed}/{len(tests)} tests passed")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(_run_all())
