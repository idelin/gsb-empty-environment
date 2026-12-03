# cv2x1609 — IEEE 1609.2 C-V2X / WAVE verification library

`cv2x1609` is an embeddable, dependency-free C++17 library for offline
verification of IEEE 1609.2 `Ieee1609Dot2Data` (`SignedData`) and
`CertificateBase` version 3 objects. It is intended for RSUs, OBUs, and
vehicle security modules that receive BSM, SPaT, MAP, or other signed
application messages.

The OER decoder is written directly against ISO/IEC 8825-7 rules. Cryptography
is injected by the host through ECDSA P-256/P-384 and SHA-256 callbacks; the
library itself has no OpenSSL or other external dependency.

## Security properties

- Strict canonical OER decoding:
  - fixed-size and variable-length unsigned integers,
  - shortest-form length determinants only (rejects `0x80`, leading zero
    octets, long form for values below 128, and lengths beyond the bounded
    input),
  - optional-field preamble bitmasks and extension preambles,
  - bounded open types for extension additions.
- Full `CertificateBase` parsing:
  - `explicit` and `implicit` certificate types,
  - `CertificateId`, `cracaId` (3 octets), `crlSeries`,
  - `ValidityPeriod` (`Time32` seconds plus `Duration` unit conversion),
  - `GeographicRegion`: circular, rectangular-list, and identified regions,
  - `SubjectAssurance`, `appPermissions`, `certIssuePermissions`,
    `certRequestPermissions`, and `verifyKeyIndicator`.
- Trust-chain arbitration:
  - resolves issuers by `HashedId8` = last 8 octets of SHA-256 over the full
    COER-encoded certificate,
  - walks from the leaf to a configured trust anchor,
  - verifies explicit certificate signatures from the root down,
  - reconstructs implicit certificate public keys through a host callback.
- Signature semantics:
  - certificate signature input is
    `SHA-256(SHA-256(tbsCertificate) || SHA-256(issuerCertificate))`,
  - `SignedData` signature input is
    `SHA-256(SHA-256(tbsData) || SHA-256(leafCertificate))`.
- Policy enforcement on every chain edge:
  - child `ValidityPeriod` must be a subset of the issuer's,
  - child `GeographicRegion` must be strictly contained by the issuer's,
  - the issuer's `certIssuePermissions` must cover the child's PSIDs and SSPs,
  - `minChainLength` / `chainLengthRange` must permit the chain depth.
- Message enforcement:
  - `HeaderInfo.psid` and the caller-declared SSP bitmap (or opaque SSP) must
    be explicitly authorized by the leaf `appPermissions`,
  - `HeaderInfo.generationTime` must lie in the leaf validity interval,
  - `HeaderInfo.generationLocation` must lie in the leaf region when the leaf
    is geographically bounded,
  - leaf and issuer certificates are checked against an injected CRL store
    keyed by `HashedId8`.

## Layout

```
include/cv2x/common.hpp      error/result types, HashedId types, coordinates
include/cv2x/oer.hpp         strict OER reader/writer
include/cv2x/sha256.hpp      dependency-free SHA-256 helper
include/cv2x/crypto.hpp      host-injected crypto callback interfaces
include/cv2x/geography.hpp   region model and containment tests
include/cv2x/1609dot2.hpp    certificate and SignedData data model/parsers
include/cv2x/verifier.hpp    trust store, CRL store, policy verifier
src/*.cpp                    implementation
tests/*.cpp                  dependency-free unit-test harness
```

## Build and test

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The test suite uses a deterministic test double for ECDSA so that the
digest/key/signature plumbing and policy engine can be exercised without a
cryptographic dependency. Production hosts should map `CryptoProvider` to
their platform crypto library.

## Minimal usage

```cpp
#include "cv2x/1609dot2.hpp"
#include "cv2x/sha256.hpp"
#include "cv2x/verifier.hpp"

cv2x::CryptoProvider crypto;
crypto.sha256 = cv2x::sha256;
crypto.verifyEcdsa = [](const cv2x::PublicVerificationKey& key,
                        const cv2x::Bytes& digest,
                        const cv2x::EcdsaSignature& sig) {
    // Delegate to the host's ECDSA P-256/P-384 verifier.
    return hostVerify(key, digest, sig);
};
crypto.reconstructImplicit =
    [](const cv2x::ImplicitReconstructionInput& in)
        -> std::optional<cv2x::PublicVerificationKey> {
    // Implement ECQV reconstruction for implicit certificates, or return
    // std::nullopt if implicit certificates are not supported.
    return std::nullopt;
};

cv2x::CertificateStore store(cv2x::sha256);
auto root = cv2x::parseCertificate(rootBytes);
auto ca = cv2x::parseCertificate(caBytes);
auto leaf = cv2x::parseCertificate(leafBytes);
if (!root.ok() || !ca.ok() || !leaf.ok()) { /* reject */ }
store.add(*root.value);
store.add(*ca.value);
store.add(*leaf.value);
store.addTrustedRoot(*root.value);

cv2x::RevocationList crl;
crl.revoke(revokedId8);

cv2x::VerificationOptions options;
options.store = &store;
options.revocation = &crl;
options.nowMicroseconds = cv2x::VerificationOptions::nowSeconds(nowTai2004);
options.messageSsp = cv2x::ServiceSpecificPermissions{
    cv2x::ServiceSpecificPermissions::Kind::Bitmap, {}, sspBitmap};

auto data = cv2x::parseIeee1609Dot2Data(wireBytes);
if (!data.ok()) { /* reject malformed OER */ }

cv2x::Verifier verifier(crypto);
auto result = verifier.verify(*data.value, options);
if (!result.ok) {
    for (const auto& f : result.failures) {
        // log cv2x::errorCodeName(f.code), f.message
    }
}
```

`VerificationResult::chain` is ordered leaf first and trust anchor last.

## Deliberate strictness and limitations

- Polygonal geographic regions are rejected as unsupported rather than
  approximated.
- `IdentifiedRegion` containment is checked structurally; a coordinate cannot
  be proven inside an identified region without a geographic database, so
  point checks against identified regions fail closed.
- Only NIST P-256 and NIST P-384 keys/signatures are accepted for
  verification. Brainpool alternatives are parsed structurally but rejected
  by the policy gate.
- Implicit certificates currently use the P-256 reconstruction value form.
- A trust anchor must be explicitly configured. Its self-signature is not
  re-verified by default; set `VerificationOptions::verifyRootSelfSignature`
  when the anchor self-signature itself must be checked.
- The CRL store accepts already-validated revocation entries keyed by
  `HashedId8`; CRL signature/freshness validation is the host's
  responsibility.
- `ToBeSignedCertificate` and `HeaderInfo` encryption-key fields are outside
  the signing-verification path and are rejected as unsupported when present.

## Constants

Coordinates use the IEEE 1609.2 fixed-point representation of 1/10 microdegree
(`10^-7` degree): latitude `[-900000000, 900000000]`, longitude
`[-1800000000, 1800000000]`. Validity `start` is TAI seconds since
2004-01-01; `Time64` message timestamps are microseconds over the same epoch.
`Duration::Years` uses the standard average year of 31,556,952 seconds.
