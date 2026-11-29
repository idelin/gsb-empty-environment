# MSIX/AppX Admission Audit Library

`msixaudit` is a dependency-free C++17 static library for deep static
inspection of Windows AppX/MSIX packages. It accepts a package as a read-only
memory buffer and reports structural ZIP smuggling, BlockMap tampering, and
signature digest-binding failures without extracting files to disk.

## Build and test

```sh
cmake -S . -B build
cmake --build build
cd build && ctest --output-on-failure
```

The library and tests compile with
`-std=c++17 -Wall -Wextra -Wconversion -Werror` and have no third-party
dependencies.

## API

```cpp
#include "msixaudit/msix_audit.h"

msixaudit::AuditOptions options;
options.verify_signature =
    [](const msixaudit::SignatureView& signature, std::string& reason) {
        // Verify PKCS#7 SignedData with the caller's crypto provider and
        // enforce the desired certificate-chain policy.
        return VerifyWithMyCryptoProvider(signature, &reason);
    };

msixaudit::AuditReport report =
    msixaudit::audit_package(package_bytes, options);
if (!report.ok()) {
    for (const msixaudit::Issue& issue : report.errors) {
        std::cerr << issue.code << ": " << issue.detail << '\n';
    }
}
```

`SignatureView` exposes the full p7x bytes, the DER ContentInfo, the signed
SpcIndirectDataContent, the SignerInfo signature value, and the first embedded
signer certificate. The callback is mandatory when `require_signature` is true.
The library does not implement public-key cryptography, certificate-chain
validation, revocation, or timestamp policy; those remain injectable trust
decisions.

## Enforced checks

**ZIP container**

- EOCD must end exactly at EOF; post-EOCD bytes and unindexed gaps are rejected.
- ZIP64 EOCD, locator, and legacy EOCD fields must agree and abut exactly.
- Central directory records and local file headers must be structurally valid,
  contiguous, and non-overlapping.
- Every CD/LFH pair must have identical names, flags, methods, CRC-32, and
  resolved 32/64-bit sizes.
- Data-descriptor, encrypted, patched, and multi-disk entries are rejected.
- Normalized paths are ASCII-case-folded and treat `/` and `\` identically.
  Duplicate normalized names, `..`, absolute paths, drive/ADS colons, reserved
  device names, and Windows-trimmable components are rejected.
- Only Stored (`0`) and Deflate (`8`) are accepted. Inflation, declared size,
  and CRC-32 are checked for every entry under configurable expansion limits.

**AppxBlockMap.xml**

- DTDs, entity declarations, external entities, unknown entities, and malformed
  XML are rejected.
- `HashMethod` accepts SHA-256, SHA-384, or SHA-512 names and their W3C URI
  forms. SHA-1 and weaker methods are rejected.
- Non-reserved ZIP files and BlockMap `<File>` entries must form an exact
  one-to-one set. The four exclusions are `AppxBlockMap.xml`,
  `AppxSignature.p7x`, `[Content_Types].xml`, and
  `AppxMetadata/CodeIntegrity.cat`.
- `File Size`, `File LfhSize`, 64 KiB block boundaries, final-block remainder,
  Base64 digest lengths, and every per-block digest are checked.
- `LfhSize` is compared with the actual `30 + name_length + extra_length`
  local-header length.

**AppxSignature.p7x**

- The `PKCX` magic and a strict DER PKCS#7 SignedData envelope are required.
- The SIP signed content must contain exactly one 32-byte binding for each of
  `AXPC`, `AXCD`, `AXCT`, and `AXBM`. String, OCTET STRING, BMPString, UTF-16LE,
  UTF-16BE, and nested DER encodings are recognized.
- Digests are compared in constant time:
  - `AXCT`: SHA-256 of `[Content_Types].xml` content.
  - `AXBM`: SHA-256 of `AppxBlockMap.xml` content.
  - `AXCD`: SHA-256 of the central-directory records, excluding the signature
    record (full-CD encoding is also accepted for compatibility).
  - `AXPC`: SHA-256 of local headers plus compressed entry data, excluding the
    signature entry. Header-only and payload-only encodings are accepted for
    compatibility with historical signers.
- The injected verifier is always required to authenticate SignedData and apply
  signer-certificate policy.

## Notes

- Path case folding is ASCII. Non-ASCII names must match byte-for-byte; callers
  with Unicode case-folding requirements should pre-normalize the package or
  perform an additional platform-specific policy check.
- Default decompression limits are 512 MiB per entry and 1 GiB total; both are
  configurable in `AuditOptions`.
- `AuditReport` is non-throwing for malformed input. Callbacks that throw are
  converted into `signature.invalid` findings.
