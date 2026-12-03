# MIL-STD-1553B Bus Security Monitor

Zero-external-dependency C++17 library for offline replay and audit of
MIL-STD-1553B dual-redundant bus captures. It decodes 20-bit words,
reconstructs transactions, validates protocol ordering and timing, and emits
stable security findings for injection and bus-takeover attacks.

## Layout

- `include/m1553/m1553_monitor.hpp` — public C++17 API, data structures,
  policy and finding codes.
- `src/m1553_monitor.cpp` — word decoder, encoder helpers, per-bus
  transaction state machine and audit rules.
- `tests/test_m1553_security.cpp` — dependency-free unit tests and assertion
  runner.
- `CMakeLists.txt` — static library, test executable and CTest registration.

## Build and Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The test binary can also be run directly:

```sh
./build/m1553_unit_tests
```

In a macOS environment where `/usr/bin/ar` is an Xcode selector shim and the
active developer directory is not configured, configure with the Command Line
Tools archiver or prepend its binary directory:

```sh
PATH="/Library/Developer/CommandLineTools/usr/bin:$PATH" \
  cmake -S . -B build --fresh -DCMAKE_CXX_COMPILER=clang++
PATH="/Library/Developer/CommandLineTools/usr/bin:$PATH" \
  cmake --build build --parallel
```

## Quick Start

```cpp
#include "m1553/m1553_monitor.hpp"

#include <cstdint>
#include <vector>

using namespace m1553;

int main() {
    std::vector<TimedWord> capture;

    SecurityPolicy policy;
    policy.allowAllNormalSubaddresses();
    policy.allowModeCode(1);
    policy.allowModeCode(17);
    policy.allowRtSubaddress(3, 4);

    BusSecurityMonitor monitor(policy);
    for (const TimedWord& word : capture) {
        monitor.process(word);
    }
    monitor.finish();

    for (const Finding& finding : monitor.findings()) {
        // finding.code, severity, bus, timestamp_ns, rt_address and message
    }
}
```

For one-shot batch analysis:

```cpp
AuditReport report = auditStream(capture, policy);
// report.findings and report.transactions
```

`BusChannel::A` and `BusChannel::B` are processed by independent transaction
state machines, so interleaved dual-bus captures do not merge transactions.

## Word Format

The library uses the following 20-bit integer layout, with the first
transmitted field in the most significant bits:

```text
bits 19..17 : 3-bit synchronization header
bits 16..1  : 16-bit payload
bit 0       : odd parity over the 16 payload bits plus the parity bit
```

The default synthetic raw-word encoding models the invalid Manchester sync
slots as `110` for Command/Status words and `001` for Data words.
`SyncEncoding::FieldPattern` additionally supports the common abstract
`100` Command/Status field encoding while keeping Data as `001`.

Command payload fields are:

- RT address: payload bits `15..11`
- T/R: payload bit `10` (`true` means the RT transmits)
- Subaddress/Mode: payload bits `9..5`
- Word count/Mode code: payload bits `4..0`; count field `0` means 32 words

Status payload fields are:

- RT address: payload bits `15..11`
- Message Error: bit `10`
- Instrumentation: bit `9`
- Service Request: bit `8`
- Broadcast Command Received: bit `4`
- Busy: bit `3`
- Subsystem Flag: bit `2`
- Dynamic Bus Control Acceptance: bit `1`
- Terminal Flag: bit `0`

`encodeCommandWord`, `encodeStatusWord`, `encodeDataWord` and
`corruptParityBit` are provided for test capture generation and host
integration.

## Transaction Coverage

The state machine recognizes and validates:

- BC-to-RT receive: Command, Data Words, Status Word.
- RT-to-BC transmit: Command, Status Word, Data Words.
- RT-to-RT: receive Command, immediately following transmit Command, source
  RT Status, Data Words, receiving RT Status; addresses and declared counts
  are checked.
- Mode Command without data: Subaddress `0x00` or `0x1F`, mode code
  `0..15`, required T/R=`1`.
- Mode Command with one data word: mode codes `16..31`; write codes
  `17/20/21` require T/R=`0` and Command-Data-Status order; read codes
  `16/18/19` use Command-Status-Data order.
- Broadcast RT address `31`: BC-to-RT and broadcast mode sequences are
  tracked without an expected Status Word; any Status Word is a
  `BroadcastStatusResponse` finding.

The response-time window defaults to inclusive `4000..12000` nanoseconds.
The gap is measured from the timestamp of the canonical preceding word
(Command for immediate Status, or the final Data Word for a Data-before-Status
message) to the Status Word timestamp.

## Detection Rules

Stable `FindingCode` values include:

- `InvalidSyncHeader`, `ParityTamper`, `WordOutsideTwentyBits`
- `SubaddressNotAllowed`, `ModeCodeNotAllowed`
- `UnauthorizedHighRiskMode` for policy-unauthorized codes `0`, `4`, `6`, `8`
- `ModeDirectionViolation`
- `RtToRtCommandOrder`, `RtToRtAddressMismatch`, `RtToRtCountMismatch`
- `DataWordCountMismatch`
- `StatusAddressMismatch`, `UnsolicitedStatusWord`
- `BroadcastStatusResponse`
- `ResponseGapTooShort`, `ResponseGapTooLong`
- `DynamicBusControlAcceptance`
- `UnexpectedWordSequence`, `TransactionIncomplete`

High-risk mode codes are authorized only when explicitly present in
`SecurityPolicy::allowed_mode_codes`. The default
`SecurityPolicy::monitoringDefaults()` permits normal subaddresses `1..30`
and non-high-risk standard mode codes, but leaves Dynamic Bus Control,
Transmitter Shutdown, Inhibit Terminal Flag and Reset Remote Terminal
unauthorized.

## Test Coverage

The unit suite contains 183 assertions across:

- Exact command/status/data field and parity decoding.
- Both sync encodings and invalid sync detection.
- All legal transaction forms, including canonical RT-to-RT ordering and
  broadcast without response.
- Bus A/B state isolation.
- Parity tampering in Data and Command words.
- RT-to-RT count, address and command-order conflicts.
- Forged Status after broadcast RT `31`.
- Inclusive 4 µs/12 µs timing boundaries and out-of-window responses.
- Unauthorized mode codes `0/4/6/8` and Dynamic Bus Control Acceptance.
- Caller subaddress and mode allowlists.
- Data count and Status address mismatches.
- Mode T/R direction violations.

The test target was also verified with AddressSanitizer and
UndefinedBehaviorSanitizer.
