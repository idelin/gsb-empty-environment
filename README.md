# iSCSI Target Transport Core (C++17)

Zero-dependency iSCSI target-side transport primitives for `RFC 7143`.
The library covers wire framing, digest validation, command ordering, and
write/read data-flow control. It deliberately stops at the SCSI layer boundary:
CDB execution and storage backends are supplied by the embedding target.

## Layout

```text
include/iscsi/
  byte_order.hpp       big-endian primitives
  crc32c.hpp           Castagnoli CRC32C
  pdu.hpp              BHS model and all supported PDU factories
  codec.hpp            framed encode/decode with optional digests
  cmd_sn_window.hpp    RFC 1982 CmdSN reorder window
  write_flow.hpp       ImmediateData / unsolicited / multi-R2T write FSM
  read_flow.hpp        Data-In segmentation and optional merged status
  target_session.hpp   digest-reject, CmdSN, StatSN and write integration
src/                   linked static-library implementation
tests/                 dependency-free C++ test executable
```

Supported PDUs: SCSI Command, SCSI Response, SCSI Data-Out, SCSI Data-In, R2T,
NOP-Out, NOP-In, and Reject.

## Build And Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Every library and test translation unit is compiled with:

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## Wire Codec

`encode_pdu()` writes a 48-byte big-endian BHS, optional AHS, optional header
digest, the exact 24-bit `DataSegmentLength`, zero padding to a four-byte
boundary, and optional data digest. The header digest covers BHS plus AHS. The
data digest covers the data segment plus its zero padding, as required for iSCSI.

`PduParser` is incremental. It returns `NeedMore` until a complete frame is
buffered and reports `DigestError` with `DigestError::Header` or
`DigestError::Data` on mismatch.

```cpp
#include "iscsi/codec.hpp"

std::array<std::uint8_t, 16> cdb{};
cdb[0] = 0x2a; // WRITE(10)

iscsi::Pdu command = iscsi::Pdu::scsi_command(
    0x11223344, 17, 1, 32768, cdb, 0, false, true);

iscsi::DigestConfig digests{true, true};
std::vector<std::uint8_t> wire = iscsi::encode_pdu(command, digests);

iscsi::PduParser parser(digests);
parser.append(wire);
iscsi::ParseResult result = parser.next();
```

## Digests And Reject

`TargetSession` turns a digest failure into a Reject PDU with:

- `0x02` Header Digest Error
- `0x03` Data (payload) Digest Error

The offending PDU is discarded and the CmdSN window is not touched, so
`ExpCmdSN` does not advance. A retransmission of the same non-immediate CmdSN
can fill the gap and be delivered normally.

## Command Ordering

`CmdSnWindow` uses RFC 1982 serial-number comparison, including wrap from
`0xffffffff` to `0`. Non-immediate commands inside
`[ExpCmdSN, MaxCmdSN]` are buffered until all preceding CmdSNs arrive, then
delivered in order. Immediate commands bypass the queue and do not advance
`ExpCmdSN`. Duplicate/stale commands and commands above `MaxCmdSN` are reported
as `Duplicate` or `OutOfWindow`.

```cpp
iscsi::CmdSnWindow window(0xfffffffeu, 4u);
iscsi::CmdSnResult admitted = window.receive(command);
```

For a sliding window, pass the third constructor argument (for example `64`);
`MaxCmdSN` then follows `ExpCmdSN + 64 - 1` modulo 2^32.

## Write Flow

`WriteFlow` models one write command:

- `ImmediateData` is limited by `MaxRecvDataSegmentLength` and, when
  `InitialR2T=No`, by `FirstBurstLength`.
- With `InitialR2T=No`, unsolicited Data-Out PDUs use TTT `0xffffffff`; their
  total, including immediate data, cannot exceed `FirstBurstLength`.
- With `InitialR2T=Yes`, unsolicited Data-Out is rejected.
- R2T requests are capped by `MaxBurstLength`, and the number in flight by
  `MaxOutstandingR2T`.
- Every Data-Out is checked for TTT, exact next `BufferOffset`, per-R2T
  `DataSN`, `MaxRecvDataSegmentLength`, and overrun.

Output direction DataSN is scoped to the unsolicited sequence or to one R2T
sequence. Each such sequence starts at zero, so concurrent R2Ts may each have
DataSN `0, 1, 2, ...`.

`TargetSession` automatically starts a `WriteFlow` for commands with the W bit,
emits R2T PDUs with connection StatSNs, assembles the payload, and emits the
final SCSI Response. R2T carries the current StatSN but does not advance it;
Data-In, SCSI Response, Reject, and answered NOP-In PDUs do advance the
connection counter.

## Read Flow

`ReadFlow::build()` splits a read payload into Data-In PDUs at
`MaxRecvDataSegmentLength`, increments DataSN for each PDU, and sets F only on
the last PDU. With `merge_status=true`, the last Data-In also sets S and carries
the SCSI status, so no separate SCSI Response is emitted. With
`merge_status=false`, a SCSI Response follows the Data-In sequence.

## Integration Notes

- `TargetSession` does not execute CDBs or perform login/CHAP negotiation.
- Delivered commands are exposed in `TargetResult::delivered_commands` for the
  embedding SCSI layer.
- Read payload generation is intentionally external; use `ReadFlow` once the
  backend has produced the data.
- Reserved BHS bytes are retained on decode/re-encode to avoid corrupting
  optional or future fields.
