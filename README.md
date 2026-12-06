# BLE SMP LE Secure Connections Numeric Comparison Engine

A dependency-free C++17 implementation of the Bluetooth Low Energy Security
Manager Protocol (SMP) Secure Connections Numeric Comparison pairing path.
It includes a fixed-width NIST P-256 implementation, AES-128-CMAC, the
Bluetooth cryptographic toolbox `f4`/`f5`/`f6`/`g2`, SMP packet codecs, and a
strict one-shot pairing state machine with a security arbitration layer.

The implementation targets the cryptographic and message-order rules in
Bluetooth Core Specification v5.3, Vol. 3, Part H. It uses only the C++
standard library and an injectable random source; no OpenSSL, mbed TLS,
Boost, or other external dependency is required.

## Implemented Surface

- NIST P-256 (`secp256r1`): fixed 256-bit limb arithmetic, curve equation
  validation, point operations, scalar multiplication, and ECDH shared-secret
  derivation. The 64x64-to-128 multiplication path is implemented portably.
- AES-128 block cipher and RFC 4493 AES-CMAC with subkey generation and
  arbitrary-length messages.
- `f4`: Pairing Confirm commitment using
  `AES-CMAC_X(U || V || Z)`.
- `f5`: deterministic SALT extraction, two-counter CMAC KDF producing
  MacKey (counter 0) and LTK (counter 1), including the `btle` label,
  `256` length field, nonces, and 7-octet address parameters.
- `f6`: Pairing DHKey Check value over
  `N1 || N2 || R || IOcap || A1 || A2`.
- `g2` and six-digit zero-padded Numeric Comparison code
  (`g2(...) mod 2^32`, then `mod 10^6`).
- SMP codecs and opcodes:
  - Pairing Request `0x01`
  - Pairing Response `0x02`
  - Pairing Confirm `0x03`
  - Pairing Random `0x04`
  - Pairing Failed `0x05`
  - Pairing Public Key `0x0C`
  - Pairing DHKey Check `0x0D`
- Initiator/responder state transitions for the complete Numeric Comparison
  exchange, including locked feature parameters, commitment verification,
  numeric-code gating, mutual DHKey Check verification, and LTK/MacKey output.
- Security arbitration before ECDH:
  - reject coordinates outside the P-256 field;
  - reject points that do not satisfy `y^2 = x^3 - 3x + b`;
  - reject the encoded point at infinity / zero coordinate pair;
  - reject `PKa == PKb` public-key reflection;
  - reject `Na == Nb` random reflection;
  - reject duplicate/replayed Pairing Random values;
  - lock IO Capabilities, OOB flag, AuthReq, key size, and addresses after
    Pairing Request/Response;
  - require both sides to retain `Secure Connections` (`AuthReq 0x08`) and
    `MITM` (`AuthReq 0x04`) bits;
  - select only the mutual-confirmation Numeric Comparison IO pairs
    (`DisplayYesNo` or `KeyboardDisplay` on both sides);
  - block DHKey Check creation until the local user confirms the six-digit
    code;
  - use constant-time byte comparisons for confirm and DHKey Check values.

The engine intentionally does not implement Legacy Pairing, Just Works,
Passkey Entry, or OOB association. Those exchanges are rejected when the locked
features do not satisfy the authenticated Secure Connections Numeric
Comparison policy.

## Directory Layout

- `include/ble_smp/types.hpp`: byte arrays, status codes, random-source
  callback, and byte-order helpers.
- `include/ble_smp/aes_cmac.hpp`: AES-128 and AES-CMAC API.
- `include/ble_smp/p256.hpp`: P-256 key validation and ECDH API.
- `include/ble_smp/smp_crypto.hpp`: spec-facing `f4`, `f5`, `f6`, and `g2`
  wire-oriented helpers.
- `include/ble_smp/smp.hpp`: SMP constants, packet structures/codecs,
  arbitration policy, and `NumericComparisonEngine`.
- `src/`: implementations.
- `tests/test_smp.cpp`: dependency-free assertion suite and adversarial cases.
- `CMakeLists.txt`: static library and `smp_tests` CTest target.

All SMP multi-octet wire fields are treated as least-significant octet first.
The crypto layer converts each integer parameter to the most-significant-octet
stream required by the specification toolbox and converts CMAC outputs back to
SMP wire order at packet boundaries.

## Build And Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/smp_tests
```

The test executable uses a small built-in assertion harness and does not
require GoogleTest or any network access. The current suite contains 167
checks covering:

- AES-128 FIPS-197 block vector and RFC 4493 CMAC vectors;
- P-256 generator validation, scalar multiplication, and symmetric ECDH;
- fixed P-256 public-key/shared-secret vectors cross-checked against the Go
  standard library `crypto/elliptic` implementation;
- codec round trips and malformed-length/opcode rejection;
- a complete deterministic initiator/responder Numeric Comparison flow;
- equality of both numeric codes, MacKeys, and LTKs;
- invalid curve coordinate and out-of-range coordinate injection;
- zero/infinity public-key injection;
- public-key reflection (`PKa == PKb`);
- random reflection (`Na == Nb`) and duplicate Pairing Random replay;
- SC/MITM and Legacy downgrade rejection;
- IO capability model mismatch;
- missing user numeric confirmation and user rejection;
- locked-parameter/state-transition replay protection.

The deterministic `f4`/`f5`/`f6`/`g2` answers in the test suite were also
cross-checked against an independent Node AES-CMAC reference using the same
Bluetooth wire-order conventions.

On macOS, CMake uses `/Library/Developer/CommandLineTools/usr/bin/ar` when
that toolchain is present. If a custom toolchain is used, the archiver paths
can be overridden explicitly:

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
cmake --build build -j
```

## Engine Usage Sketch

```cpp
#include "ble_smp/smp.hpp"

using namespace ble_smp;

PairingFeatures features{};
features.ioCapability = static_cast<std::uint8_t>(IoCapability::DisplayYesNo);
features.authReq = AuthReqFlag::Bonding | AuthReqFlag::Mitm |
                   AuthReqFlag::SecureConnections;

DeviceAddress localAddress{}; // Six HCI/wire-order address bytes plus type.
DeviceAddress peerAddress{};  // Supplied by the LE connection/HCI layer.

NumericComparisonEngine initiator(
    Role::Initiator, features, localAddress, makeDefaultRandomSource(),
    peerAddress);

Packet request;
initiator.createPairingRequest(request);
// Send request.bytes[0..request.length) over SMP/L2CAP and feed the response
// to the responder engine.

Packet response;
responder.handlePairingRequest(request, response);
initiator.handlePairingResponse(response);

Packet publicKeyA;
initiator.createPublicKeyPacket(publicKeyA);
// Exchange Pairing Public Key packets, then call
// initiator.handlePeerPublicKey(publicKeyB) and
// responder.handlePeerPublicKey(publicKeyA).

// Continue with createPairingConfirm/handlePairingConfirm,
// createPairingRandom/handlePairingRandom, compare
// initiator.numericCodeText() with responder.numericCodeText(), and call
// confirmNumericComparison(true) only after the local user accepts.

Packet dhCheckA;
initiator.createDhKeyCheckPacket(dhCheckA);
// Exchange and verify Pairing DHKey Check packets.
// After completion, initiator.ltkWire() and responder.ltkWire() are equal.
```

For reproducible tests and embedded porting, pass a `RandomSource` callback
backed by the platform TRNG/entropy driver instead of the default
`std::random_device` source.

## Security Notes

The public-key check is performed inside `handlePeerPublicKey()` before
`P256::deriveSharedSecret()` is called. The arbitration layer also compares
the received key with the local key, so a reflected public key is rejected
before any ECDH operation. Random distinctness and replay checks occur while
verifying the disclosed Pairing Random against the previously stored Pairing
Confirm. Feature bits are copied into `LockedPairingParameters` once and are
not mutable through later SMP messages.

This library implements the cryptographic and protocol state-machine core;
production integrations still need transport binding, connection timeout and
retry policy, secure storage of bonded LTKs, and application-level user
confirmation UI.
