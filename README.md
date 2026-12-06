# AV2 Key Distribution and Frame Protection

Pure C++17, standard-library-only implementation of a HomePlug AV2-style
`CM_SET_KEY` key-distribution state machine and secure payload frame plane.
No OpenSSL, OS crypto, or third-party dependency is used.

## What Is Implemented

- SHA-256, HMAC-SHA256, PBKDF2-HMAC-SHA256, AES-128, AES-128-CBC with PKCS#7.
- Little-endian `CM_SET_KEY.REQ` / `.CNF` codec, including the 54-bit NID.
- STA and CCo state machines with one-shot nonce challenges, recent-nonce
  history, strict `PRN`/`PMN` serial-number ordering, CCo TEI checking, and
  NMK/NID binding.
- 15 secure `EKS` slots plus `EKS=0x0F` plaintext mode. Plaintext frames are
  rejected as soon as a secure key is installed.
- Per-`(STA_TEI, EKS)` 64-packet sliding replay windows. PKS `0`, duplicates,
  and packets older than the window are rejected.
- Authenticate-then-decrypt framing with a single `FrameResult::Rejected`
  result for MAC, length, padding, slot, downgrade, and replay failures.
- Explicit key wipe on rekey, key removal, abort, and destruction.

## Build and Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The tests include SHA-256, RFC 4231 HMAC-SHA256, PBKDF2-SHA256, FIPS-197
AES-128, and NIST CBC vectors, plus state-machine and frame-plane invariant
tests.

## Management Wire Profile

All multi-byte fields are little-endian.

| Offset | `CM_SET_KEY.REQ` (40 bytes) | `CM_SET_KEY.CNF` (25 bytes) |
| --- | --- | --- |
| 0 | `MMV = 0x02` | `MMV = 0x02` |
| 1..2 | `MMTYPE = 0x0018` LE | `MMTYPE = 0x0019` LE |
| 3 | `KeyType` | `KeyType` |
| 4..7 | `MyNonce` u32 | `MyNonce` u32 (STA nonce) |
| 8..11 | `YourNonce` u32 (STA challenge) | `YourNonce` u32 (CCo nonce) |
| 12..13 | `PRN` u16 | `PRN` u16 (echo) |
| 14..15 | `PMN` u16 | `PMN` u16 (echo) |
| 16..22 | NID, 7 bytes | NID, 7 bytes |
| 23 | `NewEKS` | `NewEKS` |
| 24..39 | `NewKey` (16 bytes) | — |
| 24 | — | `Result` (0 = success) |

`KeyType::Nmk` treats `NewKey` as a 16-byte NMK. The STA recomputes the NID
from that NMK and rejects the request if it differs from both the configured
network and the NID in the message. `KeyType::Nek` installs `NewKey` directly
as the NEK for `NewEKS`.

NID bytes use the low 54 bits; the top two reserved bits of byte 6 must be
zero. `EKS` values 0..14 are secure slots; `0x0F` is plaintext and is never a
valid `NewEKS`.

## Derivation Profile

The prompt leaves salts and iteration counts to the implementation. This
profile uses explicit domain separation:

```text
NMK  = PBKDF2-HMAC-SHA256(passphrase, "HPAV2-NMK-v1" || networkSalt,
                          10000, 16)
NID  = mask54(PBKDF2-HMAC-SHA256(NMK, "HPAV2-NID-v1", 1000, 7))
NEK  = PBKDF2-HMAC-SHA256(NMK, "HPAV2-NEK-v1" || NID || EKS, 1000, 16)
```

## Secure Frame Profile

| Offset | Field |
| --- | --- |
| 0 | EKS, low nibble; high nibble must be zero |
| 1..4 | PKS u32 LE |
| 5..20 | IV, 16 bytes |
| 21..end-32 | AES-128-CBC / PKCS#7 ciphertext |
| last 32 | HMAC-SHA256 tag |

The HMAC input is:

```text
STA_TEI(2 LE) || NID(7) || EKS(1) || PKS(4 LE) || IV(16) || ciphertext
```

The HMAC key is `SHA-256("HPAV2-PAYLOAD-AUTH-v1" || NEK)`. The AES key is the
NEK. Binding the TEI prevents replaying a valid frame under another station's
replay window.

`EKS=0x0F` plaintext frames use `EKS(1) || PKS(4 LE) || payload` and carry no
IV, ciphertext, or HMAC. They are accepted only before secure mode is
activated, and their PKS is still replay-checked.

## STA Usage

```cpp
av2::StationConfig cfg;
cfg.nid = networkNid;
cfg.ccoTei = associatedCcoTei;      // provisioned during association

av2::StationSecurity sta(cfg);
auto challenge = sta.issueChallenge();
// MAC sends this challenge to the CCo.

av2::Bytes cnf;
if (sta.handleSetKeyRequest(reqBytes, sourceCcoTei, cnf) ==
    av2::SetKeyStatus::Ok) {
    // MAC transmits cnf; after the confirmation step:
    sta.confirmSetKey();            // installs NewEKS, wipes old NEK/temp NMK
}
```

`confirmSetKey()` is deliberately separate so the link-control layer can
transmit the CNF before atomically switching slots. A failed confirmation
leaves the old active key intact. Use `abortPendingSetKey()` to discard a
staged key without switching.

The CCo side is symmetric: `beginSetKeyRequest()` emits the REQ,
`handleSetKeyConfirm()` validates the STA's nonce/counter echo and only then
installs the key.

## Rejection Model

- Management failures use detailed `SetKeyStatus` values such as
  `WrongNid`, `NonceMismatch`, `ReplayPrn`, `ReplayPmn`, `ReplayNonce`,
  `UnauthenticatedCco`, `InvalidEks`, and `InvalidKey`.
- Data-plane failures collapse to `FrameResult::Rejected`; no padding,
  authentication, slot, or replay distinction is exposed.
- A matching `YourNonce` consumes the challenge even if a later check fails,
  preventing challenge probing and retries with a consumed challenge.
- Recent CCo nonces are kept in a 32-entry history, so changing `PRN`/`PMN`
  does not make an old nonce fresh again.

This is an embeddable implementation profile, not a drop-in implementation of
every optional IEEE 1901/HomePlug AV2 management message. The `CM_SET_KEY`
field set itself has no cryptographic MIC; authentication relies on the
provisioned CCo TEI, the one-shot STA challenge, NID matching, and the
NMK-to-NID binding. The state machines are intended to be driven from one MAC
control thread.
