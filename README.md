# VMSAv8-64 Page-Table Isolation Auditor

Pure C++17, dependency-free audit library for 4 KB-granule AArch64
VMSAv8-64 Stage-1 and Stage-2 page tables. It consumes raw 64-bit descriptor
arrays, walks L0-L3, composes the two translation stages, and fails closed on
isolation violations before the tables are committed to hardware.

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

Library and tests are compiled with:

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## API

The public interface is in `include/vmsa/audit.hpp`.

- `parse_stage1(raw, level)` / `parse_stage2(raw, level)` strictly decode one
  descriptor. Invalid (`0b00`), reserved (`0b10`), illegal block/table levels,
  and misaligned block output addresses are distinguished.
- `Auditor::walk_stage1(va)` returns the IPA mapping plus Stage-1 effective
  permissions after `APTable`, `UXNTable`, and `PXNTable` tightening.
- `Auditor::walk_stage2(ipa)` returns the PA mapping plus Stage-2 `S2AP`,
  `XN`, and `MemAttr` permissions.
- `Auditor::walk(va)` returns the final Stage-1/Stage-2 permission
  intersection.
- `Auditor::audit_address(va)` validates one complete nested translation.
- `Auditor::audit_stage1_tables()`, `audit_stage2_tables()`, `audit_tables()`,
  and `audit()` recursively validate complete raw table trees. `audit()` also
  intersects Stage-1 and Stage-2 leaf intervals to check final W^X.
- `AuditReport` is fixed-capacity and allocation-free; table walking and
  per-address auditing do not allocate. The whole-configuration nested interval
  scan uses standard temporary vectors in its private implementation.

`DescriptorArena` is an optional resolver for page tables stored contiguously
as 4 KB-aligned arrays of 512 entries. Arbitrary layouts can provide their own
`TableResolver` callback.

## Decoded fields

Stage-1 leaf fields:

- `AP[2]` at bit 7 (read-only), `AP[1]` at bit 6 (EL0 accessible)
- `PXN` bit 53, `UXN` bit 54
- `AF` bit 10, `nG` bit 11
- `AttrIndx[2:0]` bits 4:2, `SH` bits 9:8
- `Contiguous` bit 52

Stage-1 table restrictions:

- `APTable[1:0]` bits 62:61. `APTable[1]` forces write-never;
  `APTable[0]` removes EL0 data access.
- `UXNTable` bit 60, `PXNTable` bit 59.

Stage-2 leaf fields:

- `MemAttr[3:0]` bits 5:2
- `S2AP[1:0]` bits 7:6 (`00` none, `01` read-only, `10` write-only,
  `11` read/write)
- `XN[1:0]` bits 54:53; `XN[1]` blocks EL1 execution and `XN[0]` blocks EL0
  execution.
- `Contiguous` bit 52

Stage-2 table descriptors use `XNTable[1:0]` bits 60:59, which OR into every
lower-level leaf.

## Enforced invariants

- User-accessible Stage-1 mappings (`effective AP[1] == 1`) must have
  `effective PXN == 1`. This blocks kernel execution of user-controlled code
  through ret2usr.
- A mapping must not be writable at any privilege level while executable at
  any privilege level. Stage-1 tables and the final nested permission
  intersection are both checked.
- A leaf with `Contiguous == 1` in an L3 or L2 table makes its aligned 16-entry
  group subject to the hardware TLB coalescing contract. All 16 entries must be
  valid leaves of the correct level, group-aligned, physically sequential, and
  identical in permission/memory attributes.
- Every Stage-2 leaf is checked against the policy's protected physical ranges.
  Any overlap with host-reserved memory or protected MMIO is rejected,
  including a 1 GB or 2 MB block that only partially overlaps a protected
  range.

Policy ranges are physical addresses:

```cpp
vmsa::ProtectedRange ranges[] = {
    {0x40000000ULL, 0x10000ULL, vmsa::ProtectedKind::Mmio},
    {0x80000000ULL, 0x200000ULL, vmsa::ProtectedKind::HostReserved},
};
vmsa::AuditPolicy policy{};
policy.protected_ranges = ranges;
policy.protected_range_count = 2;
```

Build a resolver-backed address space:

```cpp
vmsa::DescriptorArena s1_arena(stage1_words, stage1_word_count, 0x80000000ULL);
vmsa::DescriptorArena s2_arena(stage2_words, stage2_word_count, 0xC0000000ULL);
vmsa::TableView s1_root = /* table at 0x80000000 */;
vmsa::TableView s2_root = /* table at 0xC0000000 */;

vmsa::Auditor auditor(
    {s1_root, s1_arena.resolver()},
    {s2_root, s2_arena.resolver()},
    policy);

vmsa::AuditReport report = auditor.audit();
if (!report.clean()) {
    for (std::size_t i = 0; i < report.size(); ++i) {
        const vmsa::Violation& v = report[i];
        // Reject the configuration before committing it to the MMU.
    }
}
```

## Tests

`tests/audit_tests.cpp` covers:

- strict descriptor parsing and level legality
- compliant S1/S2 nested lookup and Stage-2 permission intersection
- Stage-1 hierarchical tightening through `APTable`/`PXNTable`/`UXNTable`
- ret2usr (`effective AP[1] == 1`, `effective PXN == 0`)
- writable+executable mappings
- valid and invalid 16-entry contiguous L3 and L2 groups
- Stage-2 exposure of protected MMIO and host-reserved physical ranges
