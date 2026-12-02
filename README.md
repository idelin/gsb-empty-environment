# NRPC Secure-Channel Verification Library

Pure C++17, zero third-party runtime dependencies library for the server-side
MS-NRPC (`Netlogon Remote Protocol`) challenge handshake and chained
`NETLOGON_AUTHENTICATOR` state machine. Cryptographic primitives are supplied by
the host through callbacks, so the library can use the platform crypto stack or
a vetted embedded implementation.

The implementation targets the hardened AES-SHA2 path and explicitly rejects
all-zero/low-entropy client challenges, weak NegotiateFlags downgrades, replayed
timestamps, and failed authenticators that could otherwise corrupt chain state.

## Layout

- `include/nrpc/secure_channel.hpp` — public types, wire codecs, policy, and
  `nrpc::SecureChannelAuthority`.
- `src/nrpc_secure_channel.cpp` — little-endian codecs, session-key/credential
  flow, constant-time comparison, and per-`(ComputerName, ChannelID)` state.
- `tests/test_nrpc.cpp` — self-contained assertion-based test suite.
- `tests/reference_crypto.hpp` / `tests/reference_crypto.cpp` — compact
  HMAC-SHA256 and AES-128-CFB8 reference callbacks used by the tests.
- `CMakeLists.txt` — static library and CTest target.

## Build and Test

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The test executable can also be run directly:

```sh
./build/nrpc_tests
```

When embedding the library with `add_subdirectory`, configure with
`-DNRPC_BUILD_TESTS=OFF` to build only `nrpc_secure_channel`.

Validation performed during development included the normal Release/Debug
builds plus AddressSanitizer/UBSan and ThreadSanitizer builds; all tests passed.

## Protocol Mapping

All wire integers are little-endian.

- `NETLOGON_CREDENTIAL` / challenge: exactly 8 bytes.
- `NegotiateFlags`: exactly 32 bits.
- `NETLOGON_AUTHENTICATOR`: 8-byte credential followed by a 32-bit Unix
  timestamp, total 12 bytes.

For the AES-SHA2 path, the host supplies the machine account secret as the
16-byte `M4SS` value:

```text
M4SS = MD4(UTF-16LE(machine_password))
SessionKey = HMAC_SHA256(key = M4SS, message = ClientChallenge || ServerChallenge)[0..15]
```

Netlogon credential computation is AES-128 in 8-bit CFB mode with the
protocol-mandated all-zero 16-byte IV:

```text
Credential = AES_128_CFB8_Encrypt(key = SessionKey, iv = 0x00 * 16, input)
```

The zero IV is preserved only as the MS-NRPC credential compatibility
construction. Challenge randomness and entropy are enforced separately by the
challenge policy.

The default required NegotiateFlags mask is `0x41004000`:

- `O / kStrongKey = 0x00004000` — Supports strong keys.
- `W / kAesSha2 = 0x01000000` — AES-128-CFB8 plus SHA2, bit 24.
- `Y / kSecureRpc = 0x40000000` — Supports Secure RPC, the MS-NRPC sign/seal
  negotiation bit checked by hardened domain controllers.

The library does not implement DES/MD5 fallback key derivation. A flags value
missing any required bit is rejected before cryptographic verification.

## Usage

```cpp
#include "nrpc/secure_channel.hpp"

nrpc::CryptoCallbacks callbacks;
callbacks.hmac_sha256 = [](const std::uint8_t* key, std::size_t key_len,
                            const std::uint8_t* message, std::size_t message_len,
                            std::uint8_t* digest) -> bool {
    // Host HMAC-SHA256 implementation; write exactly 32 digest bytes.
    return true;
};
callbacks.aes128_cfb8_encrypt = [](const nrpc::SessionKey& key,
                                    const std::array<std::uint8_t, 16>& iv,
                                    const std::uint8_t* input,
                                    std::size_t input_len,
                                    std::uint8_t* output) -> bool {
    // AES-128-CFB8 byte-feedback encryption. For Netlogon credentials, iv is zero.
    return true;
};

nrpc::SecureChannelAuthority authority(std::move(callbacks));

nrpc::HandshakeRequest request;
request.channel = {"DC01$", /*channel_id=*/7};
request.client_challenge = client_challenge;
request.server_challenge = server_challenge;
request.negotiate_flags = 0x61004000u;
request.machine_nt_hash = m4ss;
request.client_credential = client_credential;

const nrpc::HandshakeOutcome handshake = authority.complete_handshake(request);
if (handshake.status != nrpc::Status::Ok) {
    // Map nrpc::Status to RPC STATUS_ACCESS_DENIED / STATUS_DOWNGRADE_DETECTED.
}

nrpc::Authenticator authenticator = nrpc::decode_authenticator(wire_12_bytes);
const nrpc::AuthenticatorOutcome result =
    authority.verify_authenticator(request.channel, authenticator, now_seconds);
if (result.status == nrpc::Status::Ok) {
    const nrpc::AuthenticatorWire reply_wire =
        nrpc::encode_authenticator(result.server_authenticator);
    // Return reply_wire as the NETLOGON_AUTHENTICATOR response parameter.
}
```

For each accepted authenticator, the library computes:

```text
seed = little_endian_u64(ClientStoredCredential) + Timestamp (mod 2^64)
expected = AES_128_CFB8(SessionKey, zero_iv, seed)
```

The comparison is constant-time. Only after timestamp validation, credential
comparison, and server-return credential generation succeed does the channel
atomically replace `ClientStoredCredential` with the received credential and
advance the accepted timestamp. Failed or out-of-order calls leave the committed
chain untouched.

Timestamp ordering uses modular 32-bit forward progress so equal timestamps and
ordinary rollbacks are rejected while a genuine `uint32_t` wrap is accepted at
the circular boundary. The clock window uses the same modular distance and the
default skew is 300 seconds.

## Test Coverage

- Little-endian codec round trips and exact wire bytes for flags/authenticator.
- Fixed HMAC-SHA256/AES-CFB8 vectors cross-checked against an independent
  Node.js `crypto` oracle.
- Legal AES-SHA2 channel establishment, mutual server credential generation,
  and multiple chained authenticator updates.
- All-zero, constant-byte, and low-distinct-byte client challenge rejection.
- Missing AES-SHA2, strong-key, or Secure RPC bits and legacy-only flags.
- Timestamp equal replay, fallback, outside-window rejection, and 32-bit wrap.
- Bad credential rejection without advancing stored credential/timestamp.
- Different `ComputerName`/`ChannelID` isolation and unknown channels.
- Sixteen concurrent duplicate authenticators with exactly one accepted update.

The library itself remains callback-driven; the test reference crypto is only a
test double and is not linked into `nrpc_secure_channel`.
