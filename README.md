# TZC-400 Static Verifier (`tzc400`)

An embeddable, dependency-free **C++17 static library** that verifies an ARM
CoreLink TZC-400 TrustZone Address Space Controller register snapshot before
the boot firmware locks the controller. It decodes the nine region filters
(region 0 plus regions 1..8) and the NSAID permission matrices, reconstructs
the effective per-address/per-filter permissions using TZC-400 hardware hit
semantics, and audits TEE/BL31 isolation policy.

No third-party dependencies are used; the implementation only requires the
C++17 standard library plus the compiler-provided `__uint128_t` for overflow-
safe 64-bit interval arithmetic.

## Layout

```
include/tzc400/
  registers.hpp   raw 32-bit register view and bit-field constants
  model.hpp       decoded TzcModel / RegionModel, Issue and Report
  parser.hpp      snapshot decoding + structural constraint checks
  permission.hpp  discrete interval permission table and decide()
  audit.hpp       TEE isolation policy and run_audit()
  tzc400.hpp      umbrella header
src/              library implementation (built into libtzc400.a)
tests/test_main.cpp  self-contained unit tests (no test framework needed)
CMakeLists.txt    static library + ctest target
```

## Building

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

The library and tests compile with
`-std=c++17 -Wall -Wextra -Wconversion -Werror` and produce zero warnings.

## Usage

```cpp
#include "tzc400/tzc400.hpp"

tzc400::RegisterSnapshot snapshot = capture_hardware_registers();

tzc400::Report report;
tzc400::TzcModel model = tzc400::parse_snapshot(snapshot, report);
tzc400::PermissionTable table =
    tzc400::PermissionTable::build(model, report);

// Arbitrary (state, NSAID 0..15, read/write) decision on any filter.
tzc400::Decision d = table.decide(
    /*address*/ 0x80001000, /*filter*/ 0,
    tzc400::SecurityState::NonSecure, tzc400::AccessKind::Read,
    /*nsaid*/ 3);

tzc400::AuditPolicy policy;
policy.secure_private_ranges.push_back({0x80000000, 0x80008000});
bool ok = tzc400::run_audit(table, policy, report);
if (!ok) {
    // report.to_string() lists every violation with addresses/NSAIDs.
}
```

## What is verified

### 1. Register parsing and structural constraints

- `BUILD_CONFIG` address width and filter count, `GATE_KEEPER`,
  `SPECULATION_CTRL`, and every region's base/top/attributes/`ID_ACCESS`.
- Region 0 must span the whole physical address space, enable every
  implemented filter, and never use subregion disable.
- Regions 1..8: 4 KiB-aligned base (low 12 bits `0x000`), top low 12 bits
  `0xFFF`, `top >= base`, no 64-bit wrap, top inside `address_width`.
- When `subregion_dis != 0`: region size >= 32 KiB and a multiple of eight
  pages so the region splits into eight equal subregions.

### 2. Region overlap and effective permissions

- A discrete interval table is built per filter from every region and
  subregion boundary.
- If two of regions 1..8 actively cover one address on the same filter the
  TZC-400 priority is undefined; the address is flagged `Conflict` and an
  `REGION_OVERLAP_CONFLICT` error with both region indices is emitted.
- A single region 1..8 hit overrides region 0; otherwise region 0 applies.
- A closed gate-keeper path and conflict segments fail closed (`Deny`).

### 3. TEE isolation audit

- (a) Every secure-private range is unreachable from any Non-Secure NSAID
  for both reads and writes (`SECURE_RANGE_LEAK`).
- (b) No effective subregion overlap exists between regions 1..8.
- (c) Gate-keeper closure (`GATE_READ_CLOSED`/`GATE_WRITE_CLOSED`) and
  missing `filter_en` bits (`REGION_FILTER_OMITTED`) detect inconsistent
  multi-channel protection.
- (d) NSAID masters cannot write read-only firmware
  (`FIRMWARE_WRITE_ALLOWED`) or read/write another master's exclusive
  buffer (`BUFFER_CROSS_ACCESS`).

## Test coverage

The unit tests include legal region 0..8 divisions, a subregion disable mask
that exposes a secure memory tail, two high-priority region overlap
conflicts, NSAID read/write mask over-privilege, exclusive-buffer cross
access, gate-keeper and `filter_en` channel misconfiguration, alignment and
64-bit top wrap rejection, region-0 constraint failures, and a full 64-bit
address-space configuration.
