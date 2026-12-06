# CBASS Firewall Isolation Library

`cbass_firewall` is a C++17, standard-library-only firewall model for
Texas Instruments Jacinto 7 / K3 CBASS-style interconnect decoders. It
combines register-slot decoding, foreground/background arbitration,
per-`PrivID` permission checks, atomic burst validation, irreversible
locking, and channel-owner enforcement.

The library has no external dependencies and is usable from firmware
management code or a host-side interconnect simulator.

## Build And Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The public header is `include/cbass/firewall.hpp`. A consumer can link
the `cbass_firewall` target and include:

```cpp
#include "cbass/firewall.hpp"
```

## Register Slot Layout

`decode_region_slot_le()` expects one 32-byte little-endian slot:

| Offset | Word | Meaning |
|---:|---:|---|
| `0x00` | 32-bit | `CONTROL` |
| `0x04` | 32-bit | `START_ADDRESS[31:0]` |
| `0x08` | 32-bit | `START_ADDRESS[63:32]` |
| `0x0C` | 32-bit | `END_ADDRESS[31:0]` |
| `0x10` | 32-bit | `END_ADDRESS[63:32]` |
| `0x14` | 32-bit | `PERMISSION[0]` |
| `0x18` | 32-bit | `PERMISSION[1]` |
| `0x1C` | 32-bit | `PERMISSION[2]` |

`encode_region_slot_le()` emits the same layout. Decoding and encoding
read bytes explicitly, so they are independent of host endianness.
Register decoding only checks the image length; alignment and ordering
are validated when the decoded slot is written to a `Firewall`.

### CONTROL Bits

| Bit | Flag |
|---:|---|
| 0 | `ControlEnable` |
| 1 | `ControlLock` |
| 2 | `ControlBackground` |
| 3 | `ControlCacheable` |
| 4 | `ControlReportSecure` |
| 5 | `ControlReportNonsecure` |
| 6 | `ControlReportPrivilege` |
| 7 | `ControlReportDebug` |

Reporting bits are preserved by the register codec. Violations are also
latched in the `Firewall` object for firmware inspection.

### PERMISSION Word And Mask

In each permission word:

- Bits `7:0` are the 8-bit `PRIV_ID`.
- Bits `23:8` are the 16-bit permission mask.
- Bits `31:24` are reserved and read as zero.

`PRIV_ID == 0xC3` is the wildcard. Every other 8-bit value is an exact
identity. Every permission word decoded from a register image is marked
configured. Programmatically default-constructed slots are ignored until
assigned a value; `{priv_id, mask}` construction marks a slot configured,
which allows an explicit `mask == 0` deny policy.

Permission mask bits:

| Bit | Flag |
|---:|---|
| 0 | `PermissionRead` |
| 1 | `PermissionWrite` |
| 2 | `PermissionExecute` |
| 3 | `PermissionSecure` |
| 4 | `PermissionNonsecure` |
| 5 | `PermissionPrivileged` |
| 6 | `PermissionUser` |
| 7 | `PermissionDebug` |
| 8 | `PermissionData` |

A transaction requires one flag from each relevant pair plus its
operation flag:

```text
secure/nonsecure + privileged/user + debug/data + read/write/execute
```

## Region Semantics

`START_ADDRESS` and `END_ADDRESS` must both be 4KB aligned. They denote
an inclusive closed page range: pages from `START_ADDRESS` through
`END_ADDRESS` are covered. For example, `[0x1000, 0x3000]` covers the
pages beginning at `0x1000`, `0x2000`, and `0x3000`.

Enabled foreground regions must not overlap. Enabled backgrounds are
limited to one and are consulted only when no foreground region contains
the relevant 4KB page. A disabled region does not participate in
arbitration or foreground/background cardinality checks, but its address
layout is still validated when written.

For each page in a burst, the selected region's permission slots are
evaluated as follows:

1. If at least one concrete slot matches the transaction `PrivID`, only
   concrete slots can authorize the access. Wildcards are ignored. Every
   matching concrete policy must permit the request; any concrete deny is
   final.
2. If no concrete slot matches, wildcard slots may authorize the access.
3. The access is allowed only when a selected slot mask contains every
   required bit.

This ordering prevents a permissive wildcard from weakening a concrete
`PrivID` policy.

## Burst Atomicity

`check_access()` validates `[address, address + length)`. It rejects:

- zero-length requests;
- 64-bit end-address overflow;
- invalid operation values;
- pages with no active foreground or background region;
- pages whose selected region denies permission.

A burst that crosses foreground, background, or region boundaries is
checked as contiguous 4KB segments. A denial on any segment rejects the
whole burst; the interface never reports or applies a partial transfer.
The first unauthorized page is reported in `fault_page`, and
`slot_index` identifies the denying region slot when applicable.

## Locking And Channel Ownership

`CONTROL.LOCK` makes a configured region slot immutable through this API.
Addresses, permissions, enabling/background configuration, reporting bits,
and the lock bit itself cannot be changed afterward. There is intentionally
no path to clear a lock. A rejected write leaves the prior slot unchanged
and latches a configuration violation.

For a channelized firewall, construct the object with
`FirewallOptions::owner_priv_id`. Only that exact writer `PrivID` can
modify slots or clear a latched violation. Any non-owner attempt is
rejected, leaves state unchanged, and replaces the latched violation with
the newest violation record. `violation_count()` remains cumulative.

## Example

```cpp
#include "cbass/firewall.hpp"

cbass::RegionConfig region;
region.control.enable = true;
region.start_address = 0x0010'0000;
region.end_address = 0x0010'3000;
region.permissions[0] = {
    0x21, cbass::PermissionRead | cbass::PermissionSecure |
          cbass::PermissionPrivileged | cbass::PermissionData
};
region.permissions[1] = {
    cbass::kWildcardPrivId,
    cbass::PermissionRead | cbass::PermissionWrite |
        cbass::PermissionSecure |
        cbass::PermissionPrivileged | cbass::PermissionData
};

cbass::Firewall firewall(8, 0x77);
cbass::ConfigResult write = firewall.write_region(0, region, 0x77);

cbass::AccessRequest access;
access.priv_id = 0x21;
access.is_secure = true;
access.is_privileged = true;
access.operation = cbass::AccessOperation::Write;
access.address = 0x0010'0000;
access.length = 0x100;

cbass::AccessDecision decision = firewall.check_access(access);
if (!decision.allowed) {
    // decision.reason == cbass::Reason::PermissionDenied
    // The concrete 0x21 policy overrides the wildcard policy.
}
```

## Tests

The CTest suite covers:

- foreground precedence and background fallback;
- foreground overlap and background uniqueness rejection;
- concrete `PrivID` precedence over wildcard permission;
- secure/nonsecure, privileged/user, debug/data, and R/W/X mask checks;
- multi-page bursts crossing region and background boundaries;
- hole and 64-bit overflow rejection with whole-transaction denial;
- irreversible lock enforcement;
- channel owner mutation rejection and violation latching;
- little-endian slot decode/encode.

`Firewall` does not provide internal synchronization; callers should
serialize configuration and access checks if one instance is shared
between threads.
