# NSH Guard

C++17, static library for strict NSH (RFC 8300) frame codec and RFC 9145-style
metadata/path integrity enforcement. It uses only the C++17 standard library
and includes an internal SHA-256/HMAC-SHA-256 implementation with
constant-time tag comparison.

## Build and Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The library and test target use `-Wall -Wextra -Wpedantic`. A verification
build also used `-Werror`; the self-contained test suite reports 116 checks
with zero failures.

Direct strict warning compile:

```sh
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -Iinclude \
  src/status.cpp src/sha256.cpp src/hmac.cpp src/nsh_codec.cpp \
  src/rfc9145.cpp src/policy.cpp tests/test_nsh_guard.cpp \
  -o nsh_guard_tests
```

The CMake configuration probes `/Library/Developer/CommandLineTools/usr/bin/ar`
when the default `/usr/bin/ar` Xcode shim is unavailable in this macOS
environment.

## Wire Format

The codec uses the RFC 8300 big-endian bit layout:

- Base Header, four bytes:
  - `Ver[1:0] = 0`
  - `O`
  - `U` reserved bit, must be zero
  - six-bit `TTL`, split across base bytes 0 and 1
  - six-bit `Length`, in 4-byte words
  - four reserved bits in the high nibble of base byte 2, must be zero
  - four-bit `MD Type` in the low nibble of base byte 2
  - eight-bit `Next Protocol` in base byte 3
- Service Path Header: 24-bit `SPI` followed by eight-bit `SI`.
- `MD Type = 1`: exactly 16 fixed context bytes; `Length = 6`.
- `MD Type = 2`: aligned TLV list.

Each MD Type 2 TLV has a four-byte header:

- 16-bit Metadata Class, big endian;
- Type byte: bit 7 is the critical `C` flag and bits 0..6 are the TLV type;
- Length byte: bit 7 is reserved and must be zero; bits 0..6 are the Metadata
  byte count;
- Metadata bytes followed by zero padding to a 4-byte boundary.

The RFC 9145 MAC TLV uses Metadata Class `0x0000` and Type `0x02`; the parser
also recognizes RFC 9145 Type `0x03` as a MAC TLV. Its value is:

```text
uint16 Key Identifier (big endian)
uint8  Mode: 1 = immutable NSH headers + metadata; 2 = also inner payload
uint8  Algorithm: 1 = HMAC-SHA256-128; 2 = HMAC-SHA256-256
bytes  Authentication tag (16 or 32 bytes)
```

The signed input is the complete NSH header/context region with `TTL`, `SI`,
and the MAC tag slot zeroed. For `Mode = 2`, all bytes after the NSH header
are appended. The tag is the truncated or full HMAC-SHA-256 output.

## Embedding API

```cpp
#include "nsh_guard/nsh_guard.hpp"

using namespace nshguard;

NshPacket packet;
packet.ttl = 63;
packet.spi = 0x0A0B0C;
packet.si = 10;
packet.next_protocol = static_cast<std::uint8_t>(NextProtocol::Ipv4);
packet.payload = inner_packet_bytes;

Tlv policy_tlv;
policy_tlv.metadata_class = POLICY_CONTEXT_CLASS;
policy_tlv.type = POLICY_CONTEXT_TYPE;
policy_tlv.critical = true;
policy_tlv.value = hexDecode("01020304");
packet.tlvs.push_back(policy_tlv);

Bytes key = /* key material */;
Bytes protected_frame;
MacInfo mac;
Status status = protectFrame(
    packet, key, /*key_id=*/0x1001,
    MacMode::HeadersMetadataAndPayload,
    MacAlgorithm::HmacSha256_256,
    protected_frame, &mac);

ForwardingGuard guard;
guard.addKey(KeyRecord{
    0x1001, key, /*tenant=*/1, {0x0A0B0C},
    /*valid_from=*/1700000000, /*valid_until=*/2000000000});
guard.addRoute(PathRoute{
    0x0A0B0C, /*tenant=*/1,
    /*minimum_si=*/1, /*entry_si=*/10, /*expected_si=*/10,
    /*require_exact_si=*/true, /*required_mac_mode=*/2});

InspectionReport report;
Status verdict = guard.inspectFrame(protected_frame, /*now_unix=*/1700000000, &report);
if (!verdict.ok()) {
    // Drop and log errorCodeName(verdict.code) and verdict.message.
}
```

The built-in parser recognizes the documented policy TLV class/type as a
singleton; applications can also use non-critical private TLVs.

## Enforced Invariants

- Reject Version != 0, nonzero base reserved bits, and invalid Length.
- Reject malformed TLV length reserved bits, overruns, and nonzero padding.
- Reject unknown critical TLVs, multiple MAC TLVs, and duplicate singleton
  policy TLVs.
- Reject `TTL == 0`, unknown SPIs, SI values above the configured entry,
  SI below the legal interval, and SI values outside the expected chain step.
- Reject missing MAC, `MD Type = 1` on a MAC-policy SPI, and MAC Mode below
  the route requirement (for example Mode 1 on a Mode-2 policy).
- Bind each Key Identifier to allowed SPIs and a Unix-time window; a valid tag
  for tenant A cannot authorize tenant B's SPI.
- Isolate `O=1` frames carrying ordinary IP/Ethernet/MPLS user data or an
  unrecognized non-OAM payload protocol; recognized IOAM/SFC Active OAM and
  empty probe headers are handled through the OAM path.

## Layout

- `include/nsh_guard/` — public C++17 headers.
- `src/` — SHA-256, HMAC, NSH codec, RFC 9145 MAC engine, and policy guard.
- `tests/test_nsh_guard.cpp` — self-contained assertion suite and CTest target.
