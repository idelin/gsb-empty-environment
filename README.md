# EAP-AKA' Gateway Verification Library

A zero-third-party-dependency C++17 implementation of the EAP-AKA' (RFC 5448 /
RFC 9048, EAP Type `0x32`) frame codec, security policy checks, key derivation,
and gateway session state machine for a 5G non-3GPP access gateway.

HMAC-SHA-256 and Milenage are deliberately injected by the host. The library
contains no cryptographic provider or Milenage implementation; the test suite
includes a compact SHA-256/HMAC-SHA-256 implementation and a deterministic
Milenage test double.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The test executable can also be run directly:

```sh
./build/eap_aka_prime_tests
```

The CMake target is the static library `eap_aka_prime`; the public umbrella
header is `include/eap_aka_prime/eap_aka_prime.hpp`.

## Module layout

- `include/eap_aka_prime/frame.hpp`, `src/frame.cpp`: big-endian EAP-AKA'
  header decoding, 4-byte-aligned TLV parsing/encoding, exact length and zero
  padding checks, protected-attribute duplicate rejection, and `AT_MAC`
  placeholder handling.
- `include/eap_aka_prime/kdf_policy.hpp`, `src/kdf_policy.cpp`: non-empty
  `AT_KDF_INPUT`/network-name binding, ordered `AT_KDF` bid validation,
  duplicate/removal/reorder detection, and highest-version selection.
- `include/eap_aka_prime/sqn.hpp`, `src/sqn.cpp`: 48-bit `SQN = SEQ || IND`
  parsing, per-IND `SEQ_MS` window, step limit, and resynchronization budget.
- `include/eap_aka_prime/crypto.hpp`, `src/kdf.cpp`: injected HMAC-SHA-256,
  RFC 5448 key derivation, HMAC-SHA-256-128 `AT_MAC` calculation, and
  constant-time verification.
- `include/eap_aka_prime/gateway.hpp`, `src/gateway.cpp`: authenticator-side
  state machine for challenge creation, response/`AT_RES`/`AT_MAC` verification,
  `Sync-Failure`/`AT_AUTS` recovery, and the per-session resync hard limit.
- `include/eap_aka_prime/challenge_guard.hpp`, `src/challenge_guard.cpp`:
  strict inbound `AKA'-Challenge` verification used to exercise the same
  AMF/SQN/KDF/MAC checks and to produce a `Sync-Failure` response.
- `tests/`: C++17 assertions and required attack/recovery scenarios.

## Callback contract

The host supplies:

```cpp
using HmacSha256Fn =
    std::function<bool(eapaka::ByteView key, eapaka::ByteView message,
                       eapaka::FixedBytes<32>& digest)>;

using MilenageChallengeFn =
    std::function<eapaka::Status(const eapaka::MilenageChallengeRequest&,
                                 eapaka::ChallengeVector&)>;

using MilenageResyncFn =
    std::function<eapaka::Status(eapaka::ByteView rand, eapaka::ByteView auts14,
                                eapaka::AutsRecovery&)>;
```

The Milenage challenge callback returns `AK` (6 bytes), `CK`/`IK` (16 bytes
each), `RES` (4..16 bytes), and `MAC-A` (8 bytes). The resync callback verifies
`MAC-S` inside the 14-byte `AT_AUTS` and returns the recovered 6-byte
`SQN_MS`. A separate `MilenageAkFn` and `MilenageAutsGeneratorFn` are provided
for the peer/guard side of a synchronization exchange.

`ByteView` is non-owning. Callers must keep the referenced key, message,
identity, and attribute buffers alive for the duration of the called function;
the library's state machine keeps its own pending buffers.

## Key derivation

The implementation follows the RFC 5448/3GPP binding formula:

```text
S = 0x20 || NetworkName || be16(NetworkNameLength)
    || (SQN XOR AK) || be16(6)
CK' || IK' = HMAC-SHA-256(CK || IK, S)
```

Then RFC 5448 `PRF'` generates 208 bytes:

```text
MK = PRF'(IK' || CK', "EAP-AKA'" || Identity)
K_encr = MK[0..15]
K_aut  = MK[16..47]
K_re   = MK[48..79]
MSK    = MK[80..143]
EMSK   = MK[144..207]
```

`AT_MAC` is HMAC-SHA-256 truncated to its first 16 bytes. The `AT_MAC` value is
zeroed in a copy of the complete frame before computing the MAC; comparison is
constant time.

## Security policy notes

- `AT_AUTN` requires AMF bit 15 (`0x8000`) to be set. A cleared separation bit
  is rejected as `AmfSeparationBitClear`.
- The default SQN split uses 5 IND bits and 43 SEQ bits, matching the 3GPP
  `SEQ || IND` layout. The index width and delta are configurable.
- A stale or too-large SQN step produces `SqnReplay` or `SqnJumpTooLarge`; the
  guard can build an EAP-Response/`Sync-Failure` containing `AT_AUTS`.
- The gateway counts every processed synchronization attempt and enforces
  `GatewayConfig::max_resyncs`; further attempts return
  `ResyncLimitExceeded` and terminate the session.
- The default hardened bid is the ordered list `[1, 2]`, with numeric highest
  version selected and exact order/set enforced. RFC 9048 currently assigns only
  KDF value `1` in the IANA `AT_KDF` registry; value `2` is supported here as a
  policy-controlled higher-version candidate and uses a domain-separated PRF
  label. A strict standards-only deployment can configure
  `canonical_bid = {1}`, `supported_kdfs = {1}`, and
  `required_selected_kdf = 1`.

## Test coverage

The CTest binary covers 183 checks across:

- Normal challenge/response with matching `CK'`, `IK'`, `MK`, `K_encr`,
  `K_aut`, `MSK`, and `EMSK`.
- Resynchronization from an out-of-window SQN through `AT_AUTS`, AUTS/MAC-S
  recovery, a fresh challenge, and successful response.
- `AT_KDF` shortening/reordering and `KdfBiddingDown` rejection.
- AMF separation-bit clearing.
- SQN rollback/replay and window delta boundaries.
- Repeated `Sync-Failure` storm and the hard resync cap.
- `AT_MAC` and `AT_RES` tampering.
- Malformed EAP length/type/reserved fields, truncated TLVs, non-zero padding,
  duplicate protected attributes, all supported method subtypes, and standard
  SHA-256/HMAC test vectors.
