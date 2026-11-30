# CXL 3.0 HDM decoder & memory-tiering translation core

An embeddable, dependency-free C++17 library that models the host-firmware side
of CXL 3.0 memory pooling: multi-level HDM (Host-Managed Device Memory) decoders
and exact, bidirectional **HPA <-> (Target Device, DPA)** address translation.

It implements the interleave arithmetic of **CXL 3.0 §8.2.4.20**, including the
new non-power-of-two 3/6/12-way modulo-3 interleave, on top of the classic
1/2/4/8/16-way power-of-two bit-deletion interleave.

The library compiles with zero warnings under
`-std=c++17 -Wall -Wextra -Wconversion -Werror` and uses only the C++ standard
library.

## What is modelled

1. **HDM decoder registers and commit constraints**
   - `Base`/`Size` are 256 MiB aligned, `Size` is non-zero.
   - Interleave granularity `IG` in {256 B, 512 B, 1 KiB, 2 KiB, 4 KiB, 8 KiB,
     16 KiB}.
   - Interleave ways `IW` in {1, 2, 3, 4, 6, 8, 12, 16}, matching the target
     list length.
   - In-order commit (`decoder[i]` only after `decoder[i-1]`), reverse-order
     uncommit.
   - `Lock-on-Commit`: a committed decoder is read-only until uncommitted.
   - HPA overlaps against any other committed window in the same decoder set
     are rejected, as are overlapping CFMWS root windows.
2. **Exact HPA -> (Device, DPA) and (Device, DPA) -> HPA translation**
   - Power-of-two ways: interleave-bit extraction / deletion.
   - Modulo-3 ways: integer divide-by-3 / mod-3 folding, combining the
     low-order power-of-two component with the high-order mod-3 group.
3. **Multi-level topology routing**
   - CFMWS root window -> host bridge decoder -> switch port target list ->
     endpoint DPA offset accumulation, including cascaded switches and
     contiguous `DPA_SKIP` chaining for several decoders on one device.
4. **Hot removal and commit-failure rollback**
   - Endpoint hot-remove uncommits every decoder on the affected path.
   - Injected/real commit failures leave decoder state untouched, and
     `commit_all()` rolls back a partially applied multi-decoder commit.

## Layout

```
include/cxl/types.hpp        basic types, Errc/Status/Result, address helpers
include/cxl/interleave.hpp   §8.2.4.20 folding, split/join, window helpers
include/cxl/decoder.hpp      HdmDecoder registers + DecoderSet ordering/overlap
include/cxl/engine.hpp       CFMWS/HB/switch/endpoint topology + routing
include/cxl/cxl.hpp          umbrella header
src/cxl_core.cpp             linkable static library surface (version query)
tests/test_cxl.cpp           unit tests
examples/example.cpp         routing example
```

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/cxl_example
```

Targets: `cxl::cxl` (header-only interface), `cxl::cxl_mem` (static library),
`cxl_tests`, `cxl_example`. The tests can also be built directly:

```sh
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude tests/test_cxl.cpp
```

## Address translation

For a decoder window `[base, base+size)` and an address `hpa` inside it, let

```
off    = hpa - base
x      = off / IG        granule index within the window
o      = off % IG        byte offset within the granule (pass-through)
```

`x` is split into a target slot and a packed granule index, and the device
physical address is

```
DPA = DPA_SKIP + packed * IG + o
```

The split is, for **power-of-two `IW = 2^k`** (bit extraction / deletion):

```
slot   = x & (IW - 1)
packed = x >> k
```

and for **modulo-3 `IW = 3 * 2^k`** (divide / modulo 3, low power-of-two ways
combined with the high mod-3 group):

```
q      = x >> k
slot   = (q % 3) * 2^k + (x & (2^k - 1))
packed = q / 3
```

Both cases satisfy the invariant

```
x == packed * IW + slot,     0 <= slot < IW
```

which makes the mapping a bijection and makes the inverse exact:

```
x   = packed * IW + slot
hpa = base + x * IG + o
```

Because the two formulations are the same integer `div`/`mod` by `IW`, the
library implements the power-of-two paths with shifts and masks, the
3/6/12-way paths with `/3` and `%3`, and the tests cross-check both against an
independent pure `div`/`mod` reference.

### Worked examples

`IW = 6`, `IG = 512`, `x = 13` (`k = 1`):

```
q = 13 >> 1 = 6,  low = 1
slot = (6 % 3) * 2 + 1 = 1
packed = 6 / 3 = 2          ->  x = 2*6 + 1 = 13 OK
```

`IW = 12`, `IG = 1024`, `x = 25` (`k = 2`):

```
q = 25 >> 2 = 6,  low = 1
slot = (6 % 3) * 4 + 1 = 1
packed = 6 / 3 = 2          ->  x = 2*12 + 1 = 25 OK
```

The target numbering for 6-/12-way interleave is group-major: the low `k` bits
of the slot are the power-of-two component and the high part is the mod-3
group, so `slot = 2^k * group + low`.

### Partial last round

If the window's granule count is not a multiple of `IW`, the last interleave
round is partial. The algebra still round-trips every valid granule, and
`reverse_window()` rejects DPAs that do not exist on their target.

## Decoder registers and commit rules

```cpp
cxl::DecoderConfig c;
c.base = 0x1000'0000'0000;   // 256 MiB aligned
c.size = 12ull << 30;        // 256 MiB aligned, non-zero
c.ig   = 512;                // 256 B .. 16 KiB
c.iw   = 6;                  // 1/2/3/4/6/8/12/16
c.dpa_skip = 0;              // meaningful on endpoint decoders
c.targets = {ep0, ep1, ep2, ep3, ep4, ep5};
```

`DecoderSet` enforces:

| Rule | Rejection |
| --- | --- |
| commit only in ascending index order | `CommitOrderViolation` |
| uncommit only in descending index order | `UncommitOrderViolation` |
| no overlap with a committed window | `Overlap` |
| committed decoder is read-only | `Locked` |
| commit / uncommit state validity | `NotProgrammed` / `AlreadyCommitted` |

`commit_all()` is transactional: if decoder *i* fails, decoders `0..i-1`
committed by that call are uncommitted in reverse order and `RolledBack` is
returned. `HdmDecoder::inject_commit_failure()` simulates a hardware NAK and
leaves the decoder in `Programmed` state so rollback is testable.

## Multi-level topology

```
CFMWS root window          (HPA interleaved across host bridges)
  -> Host Bridge decoders  (interleave across down-links)
    -> Switch decoders     (target list, may cascade into more switches)
      -> Endpoint decoder  (DPA offset accumulation)
```

Every level performs the same split on the offset inside its window; the
resulting slice offset is the address space seen by the selected child. The
whole chain is therefore a composition of bijections and is exactly invertible.

```cpp
cxl::Engine e;
u32 hb = e.add_node(cxl::NodeKind::HostBridge, "hb0", 1);
u32 sw = e.add_node(cxl::NodeKind::Switch, "sw0", 1);
u32 ep = e.add_node(cxl::NodeKind::Endpoint, "ep0", 1, 4ull << 30);
e.program(ep, 0, cfg5);      // endpoint decoder, iw == 1
e.commit_all(ep);
e.program(sw, 0, /* iw == 3, targets = {ep0, ep1, ep2} */ cfg);
e.commit_all(sw);
e.program(hb, 0, /* iw == 1, targets = {sw0} */ cfg);
e.commit_all(hb);
e.add_cfwm("root", 0x1000'0000'0000, 12ull << 30, 2048, 1, {hb});

cxl::Result<cxl::Translation> tr = e.translate(hpa);
//  tr.value.device, tr.value.dpa, tr.value.path (per-level slot decisions)

cxl::Result<cxl::ReverseTranslation> rv = e.reverse(dev, dpa);
//  rv.value.hpa
```

`translate()` returns a `path` of `Hop{via_cfwm, owner, decoder, slot}` records,
which makes route verification straightforward.

### DPA_SKIP chaining

When several endpoint decoders place different local windows onto one device,
their DPA ranges must be contiguous and non-overlapping:

```
decoder 0: base 0,        size 512 MiB, dpa_skip 0
decoder 1: base 512 MiB,  size 512 MiB, dpa_skip 512 MiB
```

`Engine::validate_dpa_chains()` sorts them by `dpa_skip`, requires the first
skip to be 0, each following skip to equal the previous end, and the total to
fit the device capacity. Gaps and overlaps yield `DpaSkipViolation`. In this
model intermediate (host bridge / switch) decoders must keep `dpa_skip == 0`;
the skip lives on the decoder that produces the DPA.

## Hot removal

`Engine::hot_remove(device)` marks the endpoint absent and uncommits, in
descending index order, every decoder on any path to it. Subsequent
translations that would reach it fail (`NoDecoder` / `DeviceAbsent`) instead of
silently aliasing memory. `restore(device)` followed by re-committing the path
brings it back.

## Validation

`Engine::validate()` checks static consistency: CFMWS alignment/IW/targets and
non-overlap, child decoder windows fitting inside the parent slice, intermediate
`DPA_SKIP == 0`, endpoint capacity, topology acyclicity and DPA chaining.

## Test coverage

`tests/test_cxl.cpp` runs ~7.7M checks covering:

- fold/unfold algebra for **all 8 IW x all 7 IG**, dense and 64-bit sparse,
  against an independent `div`/`mod` reference;
- explicit mod-3 cycle tables for 3/6/12-way;
- HPA -> DPA -> HPA identity over massive random sets (120k + 60k
  full-topology round-trips plus per-config random window translations);
- injectivity/coverage of the per-target DPA space;
- partial last interleave round handling;
- every commit/lock/ordering/overlap rejection path and transactional rollback;
- multi-level and cascaded-switch routing compared hop-by-hop against the
  reference;
- `DPA_SKIP` chaining and its gap/overlap failures;
- endpoint hot removal and recovery.

## Design notes / assumptions

- The HPA is carried down the hierarchy as a compacted slice offset (the
  interleave bits are consumed at each level), which is what makes each level a
  clean bijection. This is the model the routing tests compare against.
- 3/6/12-way target numbering is group-major (`slot = 2^k * group + low`), with
  the power-of-two component on the low-order bits.
- `DPA_SKIP` is interpreted per decoder (a device can host several decoders),
  which generalizes the single `CXL_HDM_DECODERn_DPA_SKIP` register to the
  multi-decoder-per-device case validated by `validate_dpa_chains()`.
- Only the standard library is used; no exceptions are thrown (all fallible
  operations return `Status`/`Result`).
