# Replay semantics contract

This document defines the exact state-machine semantics implemented by the
native core (`hftbook/native/hft_core.hpp`) and mirrored by the pure-Python
reference (`hftbook/reference.py`).  The C++ differential harness
(`native_test/`) proves the optimized core and an independent `std::map`
reference agree bit-for-bit on handcrafted scenarios, 200k dense random
events and a full 10M-event day (all 2000 sample rows, all 46 columns,
max abs diff `0.0`).

## Event stream

Events are processed strictly in array order; the array index is the
sequence number.  Five business event families are encoded as eight compact
codes (the side-bearing families split by side):

| code | name | fields used | meaning |
|---:|---|---|---|
| 1 | `ADD_BID` | oid, price, qty | new resting buy limit |
| 2 | `ADD_ASK` | oid, price, qty | new resting sell limit |
| 3 | `CANCEL_PARTIAL` | oid, qty2 | remove `qty2` from the order |
| 4 | `CANCEL_FULL` | oid | remove the whole remaining order |
| 5 | `TRADE_BUY` | price, qty | aggressive buy; consumes the ask book |
| 6 | `TRADE_SELL` | price, qty | aggressive sell; consumes the bid book |
| 7 | `MODIFY_BID` | oid, price, qty | cancel-replace on the bid side |
| 8 | `MODIFY_ASK` | oid, price, qty | cancel-replace on the ask side |

Quantities are integer lots; prices are integer ticks in the canonical
tight layout (`int32` ticks, output price = tick / `price_scale`, default
`10000.0`).  A raw-`float64` price ABI is also provided for feeds whose
prices are already floating point; those doubles are used directly as price
keys and output unchanged.

## Order book rules

* **Price priority:** the best bid is the highest live price; the best ask is
  the lowest.  Aggressive events walk levels from best to worst.
* **Time priority:** each price level is a FIFO queue of orders in insertion
  order.  Partial fills consume the head order first; a price modification is
  a cancel-replace that re-enters at the new price with fresh tail priority.
* **Aggressive matching:** a `TRADE_*` event matches `qty` against the
  opposite book while levels cross the event limit price
  (buy consumes asks with `ask_price <= limit`; sell consumes bids with
  `bid_price >= limit`).  The same matching is applied to crossing limit
  adds/modifies when `cross_match=True` (default); any remainder then rests.
  With `cross_match=False`, adds are inserted as pure resting orders.
* **Overflow protection:** a cancel removes
  `min(requested, remaining)` (full cancel removes all remaining); a trade
  consumes `min(trade_qty, level_size, order_remaining)`.  Quantities never
  go negative and oversized volumes are clamped.  All accumulation is done
  in 64-bit (trade notionals in `__int128` for the tick path).
* **Unknown order ids:** cancels/modifies referencing an id not currently
  live (never seen, already filled or already cancelled) are ignored without
  changing state.  Unknown modifies are ignored (the event amends a missing
  order).
* **Crossed-book anomalies:** crossing adds are resolved by matching so the
  book stays consistent under the default policy; under insert-only mode the
  two sides are still aggregated independently and every feature formula is
  guarded, so a transient cross never crashes or produces NaN/Inf.
* **Empty levels / zero denominators:** missing top levels are emitted as
  price `0.0` and size `0.0`.  `imbalance_top10` and `imbalance_best` are
  `0.0` when the relevant size sum is zero.  `microprice` uses the two-sided
  weighted formula only when both best levels exist; otherwise it falls back
  to the single available best price, or `0.0` for an empty book.  `mid` and
  `spread` use the same one-sided fallback convention.  `vwap_cum` is `0.0`
  before any trade.

## Sample points and output matrix

`sample_indices` are 0-based event indices; the row for index `i` is emitted
**after** applying event `i`.  Indices may be unsorted (the Python wrapper
sorts internally and returns rows in the requested order).  The matrix has
`n_samples` rows and 46 `float64` columns:

| columns | content |
|---|---|
| 0..9 | `bid_price_1..10` (price units, `0` if absent) |
| 10..19 | `bid_size_1..10` (aggregated level quantity) |
| 20..29 | `ask_price_1..10` |
| 30..39 | `ask_size_1..10` |
| 40 | `imbalance_top10 = (Σbid10 − Σask10)/(Σbid10 + Σask10)` |
| 41 | `microprice = (Pb·Qa + Pa·Qb)/(Qb + Qa)` at the best level |
| 42 | `mid_price = (Pb + Pa)/2` (one-sided fallback) |
| 43 | `spread = Pa − Pb` (`0` on a one-sided/empty book) |
| 44 | `imbalance_best = (Qb − Qa)/(Qb + Qa)` |
| 45 | `vwap_cum` — cumulative fill-notional / fill-volume across the day |

The ten levels are the ten best *distinct price levels*; each size is the
sum of all resting orders at that price (aggregated, not individual orders).

## Performance and memory design

* Single C++ pass over columnar arrays; the hot path performs no per-event
  heap allocation.
* Open-addressing hash table (`splitmix64`, linear probing, cyclic-distance
  backward-shift deletion) maps order id → dense order slot; slots and level
  slots are recycled through free lists.
* Live price levels live in dense arrays organised as an intrusive randomized
  treap (price-ordered) for best/top-10 traversal; the cached best slot is
  updated on insert/destroy so matching never walks the tree for the best.
* Canonical narrow columns are 17 bytes/event across five arrays
  (`u8` code, `u32` oid, `i32` price, `i32` qty, `i32` qty2) → 170 MB for
  10M events; 64-bit and raw-double ABIs cover wider inputs.
* Measured on the delivery machine (Apple Silicon, single core, release
  build): ~0.87–1.00 s for 10M events / 2000 samples through the shipped ABI,
  peak RSS ~230 MiB for the native process with the compact input.
