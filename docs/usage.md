# GICv3 ITS / LPI model

Zero-external-dependency C++17 implementation of the ARM GICv3 Interrupt
Translation Service command queue and the per-Redistributor LPI configuration
and pending state. The public interface is the single header
`include/gic_its/gicv3_its.hpp`; `src/gicv3_its.cpp` provides the library
version symbol.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/gic_its_demo
```

All translation units are compiled with
`-std=c++17 -Wall -Wextra -Wconversion -Werror`.

## Modeled architecture

- 32-byte little-endian ITS commands consumed in FIFO order from a ring
  backing store with `GITS_CBASER` / `GITS_CREADR` / `GITS_CWRITER`
  register shadows and circular wrap handling.
- `MAPD` binds/unbinds a `DeviceID` to an ITT base and the `Size` field
  (`EventID` width is `Size + 1` bits).
- `MAPC` binds/unbinds an `ICID` collection to a registered Redistributor
  base address.
- `MAPTI` / `MAPI` install `(DeviceID, EventID) -> (pINTID, ICID)` with
  `pINTID >= 8192`, `pINTID < 2^IDbits` and destination table bounds checks.
- `MOVI` / `MOVALL` retarget translations and migrate the pending LPI bit
  between Redistributors.
- `DISCARD` removes a translation; `CLEAR` drops the pending bit; `INV`
  invalidates one LPI configuration cache entry; `INVALL` flushes a whole
  collection's Redistributor configuration cache; `SYNC` is an ordered
  barrier.
- `translate_msi(device_id, event_id)` performs the ordered validation
  (device -> EventID range -> ITT entry -> collection/Redistributor) and sets
  the target `PENDBASER` pending bit.
- Each `Redistributor` keeps a load-through cache of the `PROPBASER`
  configuration table. Memory updates are not visible until `INV` /
  `INVALL`; `ack_highest_lpi()` arbitrates pending LPIs against
  `GICR_CTLR.EnableLPIs`, the enable bit and the current running priority.
- Illegal opcodes and invalid mappings are dropped without throwing and are
  counted in `gic_its::ItsCounters`.

## Minimal chain

```cpp
#include "gic_its/gicv3_its.hpp"
using namespace gic_its;

GicIts its;
uint32_t cpu0 = its.add_redistributor(0x80000000ULL, 1024);
its.send(make_mapd_command(0x100, 0x90000000ULL, 3));
its.send(make_mapc_command(0, its.redistributor(cpu0).gicr_base()));
its.send(make_mapti_command(0x100, 0, kLpiMinIntid, 0));

auto& rd = its.redistributor(cpu0);
rd.write_config(kLpiMinIntid, make_lpi_config(true, 0x20));
rd.set_enable_lpis(true);

if (its.translate_msi(0x100, 0).delivered()) {
    auto intid = rd.ack_highest_lpi();  // 8192
}
```

Raw command bytes can also be placed directly into `GicIts::queue_memory()`
and kicked with `write_cwriter(32)` followed by `process_queue()`.
