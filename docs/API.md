# Python API

The package is importable as `hftbook` from the workspace root (or after
`pip install -e .`).  It has **no required third-party dependencies**: the
native core is a C++17 shared library loaded through `ctypes` and the wrapper
accepts `array.array` columns, NumPy arrays and common dict/structured-array
layouts.  NumPy is used automatically when available for zero-copy arrays and
a NumPy result matrix.

## One-command verification

```bash
python3 check.py          # correctness vs the Python reference + 10M gates
python3 tests/test_engine.py
python3 bench.py --legacy # native timing + optional legacy speedup
```

The native library is built automatically by `hftbook.build_native` using
`$CXX`/`clang++`/`g++` when the shipped `hftbook/libhftbook.dylib` (or `.so`)
is missing or has the wrong architecture.  Set `HFTBOOK_LIB` to force a
specific library path.

## Canonical columnar input

```python
import array
from hftbook import replay
from hftbook.schema import ADD_BID, ADD_ASK, CANCEL_PARTIAL, CANCEL_FULL, \
    TRADE_BUY, TRADE_SELL, MODIFY_BID, MODIFY_ASK

codes  = array.array("B", [...])   # event codes 1..8
oids   = array.array("I", [...])   # order ids (uint32 in the tight path)
prices = array.array("i", [...])   # integer ticks; output price = px / 1e4
qtys   = array.array("i", [...])   # add/trade/modify quantity
qty2   = array.array("i", [...])   # partial-cancel requested volume
samples = array.array("q", [0, 1_000_000, 9_999_999])

mat = replay(codes=None, sample_indices=samples,
             codes=codes, oids=oids, prices=prices, qtys=qtys, qty2=qty2,
             price_scale=10_000.0, cross_match=True)

mat.n_samples          # len(samples)
mat.get(row, col)      # dependency-free cell access
mat.as_numpy()         # numpy.ndarray (n_samples, 46) when numpy is present
mat.bid_prices         # (n, 10) / nested lists
mat.imbalance_top10    # column 40
mat.microprice         # column 41
mat.vwap               # column 45
```

`replay(events, sample_indices)` also accepts an `hftbook.EventColumns`
object, a `dict` of arrays (field aliases: `type/code`, `order_id/oid`,
`price/px`, `volume/qty`, `cancel_volume/qty2`, `side/direction`), a NumPy
structured array, or a list of event dicts.  Human-readable labels are
classified automatically, including Chinese labels (`新增`, `部分撤单`,
`全部撤单`, `主动成交`, `价格修改`).

## Reference and generators

```python
from hftbook import generate_events, edge_scenario, replay_reference

ev = generate_events(10_000_000, n_samples=2000, seed=1234)
fast = replay(ev, ev.samples)
slow = replay_reference(ev, ev.samples)   # exact pure-Python oracle
```

`hftbook.legacy.replay_legacy` is the object-pool / ordered-list baseline used
by `bench.py --legacy` for the 30x speedup figure.

## C ABI (for other hosts)

`hftbook/native/hft_abi.cpp` exports:

* `int hft_version(void)`
* `int hft_ncols(void)` → 46
* `int hft_replay_narrow_c(code_u8*, oid_u32*, price_i32*, qty_i32*,
  qty2_i32*, n, sample_i64*, nsamp, out_f64*, out_stride, tick_scale_f64,
  flags_i32)` — contiguous canonical fast path
* `hft_replay_narrow` / `hft_replay_ticks64` / `hft_replay_f64` — strided
  variants with per-column byte strides

Return `0` on success; `-1` bad arguments; `-2` sample indices out of range
or unsorted; `-3` non-finite price; `-99` internal exception.

## Building the native library directly

```bash
make -C hftbook/native lib      # builds hftbook/libhftbook.dylib|.so
make -C native_test test        # C++ differential tests (edge + 200k random)
make -C native_test full        # + full 10M differential vs naive reference
make -C native_test bench       # 10M ABI timing + RSS
```
