# BACnet Clause 24 Security Wrapper Library (C++17)

Pure C++17 standard-library implementation of the ASHRAE 135 Clause 24
network security layer: big-endian Security Wrapper codec, HMAC-SHA-256
truncated to 128 bits, AES-128-CBC, per-device/per-key-revision 64-bit
MessageID sliding-window replay protection, bidirectional timestamp window,
and monotonic two-generation KeyRevision rotation with grace period.

The library is intended to be embedded in a BACnet router/protocol stack and
called by the network-layer send/receive engine. It has **zero external
dependencies** (no OpenSSL, no Boost, no third-party test framework).

## Wire Format

All multi-byte fields are big-endian. The Security Wrapper layout implemented
by `bacnet::clause24::encodeWrapper` / `parseWrapper`:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | `Control` bitfield |
| 1 | 1 | `KeyRevision` |
| 2 | 2 | `KeyIdentifier` |
| 4 | 4 | `SourceDeviceInstance` |
| 8 | 4 | `MessageID` (1..`0xFFFFFFFF`, never 0) |
| 12 | 4 | `Timestamp` (seconds, injectable clock) |
| 16 | variable | Destination address, present when `DestinationSpecified`: `DNET`(2) + `DLEN`(1) + `DADR[DLEN]` |
| variable | variable | Source address, present when `SourceSpecified`: `SNET`(2) + `SLEN`(1) + `SADR[SLEN]` |
| variable | variable | Body: inner NPDU/APDU plaintext (`PayloadEncrypted=0`) or AES-128-CBC ciphertext (`PayloadEncrypted=1`, PKCS#7 padding, 16-byte aligned) |
| end-16 | 16 | Signature: first 16 bytes of `HMAC-SHA-256(HMAC-key, Control .. body-end)`, present when `AuthenticationIncluded=1` |

`Control` bits (high bit first):

| Bit | Mask | Flag |
| --- | --- | --- |
| 7 | `0x80` | `PayloadEncrypted` |
| 6 | `0x40` | `AuthenticationIncluded` |
| 5 | `0x20` | `DoNotUnwrap` |
| 4 | `0x10` | `DoNotDecrypt` |
| 3 | `0x08` | `DestinationSpecified` |
| 2 | `0x04` | `SourceSpecified` |
| 1-0 | `0x03` | reserved (ignored on decode) |

### CBC IV derivation

The wire format has no explicit IV field. Both peers derive the 16-byte CBC
IV deterministically by applying AES-128 (with the AES key) as a PRF to the
15-byte authenticated tuple `KeyRevision || KeyIdentifier ||
SourceDeviceInstance || MessageID || Timestamp` zero-padded to 16 bytes
(see `deriveWrapperIv`). IV uniqueness per key follows from the MessageID
window/allocator. The low-level `Aes128`/`cbcEncryptBlocks` API accepts an
explicit IV for interop/test vectors.

## Security Invariants

1. **Encrypt-then-MAC.** Encryption is applied first; the 16-byte truncated
   HMAC covers `Control` through the end of the body and is compared with a
   constant-time accumulator (`constantTimeEqual`). `PayloadEncrypted=1` with
   `AuthenticationIncluded=0` is rejected (`EncryptedWithoutAuthentication`);
   ciphertext that is empty/non-16-aligned or has invalid PKCS#7 padding is
   rejected (`PaddingInvalid`). Padding validation accumulates mismatches
   over the full block without secret-dependent early exits. Because the MAC
   is verified before decryption, ciphertext tampering yields
   `AuthenticationFailed`; deployments should map every `SecurityEngine::open`
   failure to one external rejection to avoid an oracle.
2. **Sliding-window anti-replay.** State is keyed by
   `(SourceDeviceInstance, KeyRevision)` and holds a 64-bit bitmap plus the
   window top. `MessageID=0`, duplicates, ids below `top-63`, and the
   `0xFFFFFFFF` exhaustion latch are rejected with distinct codes
   (`MessageIdZero`, `MessageIdDuplicate`, `MessageIdTooOld`,
   `MessageIdWrapBlocked`). The send-side `MessageIdAllocator` never wraps:
   after allocating `0xFFFFFFFF` it returns `MessageIdExhausted`, forcing
   KeyRevision rotation (which opens a fresh replay domain).
3. **Time window and control conflicts.** `|Timestamp - now|` must be within
   the configured bidirectional skew (`EngineConfig::clockSkewSeconds`,
   default 300). `DoNotDecrypt=1` without `PayloadEncrypted=1` and other
   illegal combinations are rejected (`IllegalControlCombination`). The
   engine policy `requireAuthentication` (default on) rejects unauthenticated
   wrappers as unauthorized downgrade. All Control bits are themselves
   covered by the HMAC, so flag flipping breaks authentication.
4. **Monotonic key rotation.** `KeyRing` keeps the active generation and the
   previous generation during a configurable grace period. Rotation requires
   a strictly greater `KeyRevision`; equal/older revisions are refused
   (`KeyRevisionExists` / `KeyDowngrade`). At the grace deadline the legacy
   revision is latched `Revoked` permanently (moving the injected clock
   backwards cannot revive it). `SecurityEngine::seal` only emits under the
   active generation, so a stale stack cannot keep sending under a retiring
   key. `DoNotDecrypt=1` frames are authenticated but returned as raw
   ciphertext with `decrypted=false` for router forwarding.

## Layout

```
include/bacnet/clause24/
  result.hpp       Error catalogue + Result<T>/Status
  bytes.hpp        Byte/Bytes/ByteView, big-endian codecs, constant-time compare
  sha256.hpp       Streaming SHA-256 (FIPS 180-4)
  hmac.hpp         HMAC-SHA-256 and 128-bit truncation
  aes128.hpp       AES-128 block cipher, CBC, PKCS#7, IV derivation
  wrapper.hpp      Control/address/header types, encode/parse/verify
  replay.hpp       ReplayWindow, ReplayCache, MessageIdAllocator
  key_ring.hpp     KeySet, KeyRing two-generation rotation/grace
  engine.hpp       SecurityEngine seal/open facade + config/requests/results
src/               Implementations of the above
tests/             Zero-dependency unit tests (known-answer vectors + integration)
examples/demo.cpp  End-to-end seal/open/replay demo
```

## Build

Requires CMake >= 3.16 and a C++17 compiler (clang/gcc/MSVC). No network
access or package manager is needed.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Run the demo:

```sh
./build/clause24_demo
```

The library target is `bacnet_clause24` (alias `bacnet::clause24`); the
`include/` directory is propagated publicly. To consume from another CMake
project, add this directory via `add_subdirectory` and link
`bacnet::clause24`.

## Usage

```cpp
#include "bacnet/clause24/engine.hpp"
using namespace bacnet::clause24;

KeyRing ring(systemClockSeconds);             // or an injected ClockFn
ring.installInitial(/*revision=*/1, KeySet{
    /*keyIdentifier=*/1,
    aesKeyBytes,    // std::array<Byte,16> provisioned AES-128 key
    hmacKeyBytes}); // std::array<Byte,32> provisioned HMAC-SHA-256 key

SecurityEngine engine(ring, systemClockSeconds, EngineConfig{});

SealRequest req;
req.keyRevision = 1;
req.keyIdentifier = 1;
req.sourceDeviceInstance = 12345;
req.messageId = 0;                 // 0 => allocator (monotonic, no wrap)
req.timestamp = 0;                  // 0 => engine clock
req.payload = npduBytes;           // inner NPDU/APDU
req.encrypt = true;
req.authenticate = true;
Bytes frame = engine.seal(req).take();

Result<OpenResult> in = engine.open(ByteView(receivedFrame));
if (!in.ok()) { /* map every failure to a uniform protocol rejection */ }
Bytes npdu = in.value().payload;   // plaintext, or ciphertext when DoNotDecrypt
```

During key rotation call `ring.rotate(newRevision, newKeySet, graceSeconds)`
from the key-management task; the receive engine automatically accepts the
old revision until the grace deadline and then rejects it permanently.

## Test Coverage

`bacnet_clause24_tests` (registered with CTest) covers:

- SHA-256 / HMAC-SHA-256 RFC 4231 vectors and the 128-bit truncation prefix;
- AES-128 FIPS-197 block vector and NIST AES-CBC vector; PKCS#7 edge cases;
- exact big-endian field offsets, address encoding, roundtrips, malformed
  frames, control-combo validation, signature mutation detection;
- sequential/out-of-order/duplicate/old packets, 64-bit bitmap shifts,
  `0xFFFFFFFF` exhaustion and wrap blocking, per-domain isolation,
  allocator exhaustion;
- key-ring grace boundary, permanent revocation, clock rollback, downgrade
  and duplicate rejection, two-generation eviction;
- end-to-end plaintext/encrypted sealing, tamper rejection
  (header/ciphertext/signature), MAC-valid bad-padding and misaligned
  ciphertext, timestamp boundaries, rotation anti-downgrade, exhaustion
  recovery via rotation, and `DoNotDecrypt` forwarding.

## Notes for Integrators

- Crypto is a compact portable C++17 reference implementation of AES-128 and
  SHA-256 (byte-oriented AES). For high-throughput routers, replace
  `src/aes128.cpp` with a hardware-accelerated implementation behind the same
  `Aes128`/CBC interface; the protocol and verification logic are unchanged.
- Replay state grows per `(source, revision)`; add an LRU/eviction policy or
  call `SecurityEngine::resetReplay()` as appropriate for the peer set.
- Key provisioning/KDF and BACnet key-distribution services (Clause 24 key
  management) are out of scope; `KeySet` receives the raw AES-128 and
  HMAC-SHA-256 keys.
