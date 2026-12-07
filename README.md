# MAR1 Static Vulnerability Detector

A dependency-free C++17 library for parsing and statically auditing Mozilla
MAR (`MAR1`) update archives. It is intended to be embedded in a silent upgrade
gateway before a third-party update package is released to the updater.

The library only uses the C++17 standard library. Cryptographic verification is
performed by a caller-injected callback, so the gateway can use its existing
RSA/ECDSA, certificate, key-store, or HSM integration without adding a crypto
dependency to this module.

## Parsed layout

All multi-byte integers are big-endian.

| Region | Fields |
| --- | --- |
| Fixed header | `MAR1` magic, `index_offset:u32`, `file_size:u64` |
| Signature block | `signature_count:u32`; per signature: `algorithm_id:u32`, `length:u32`, raw signature payload |
| Additional sections | `section_count:u32`; per section: `block_size:u32`, `block_type:u32`, payload |
| Product metadata | TLV records with big-endian `tag/length/value`; tag `1` is channel and tag `2` is product version. Legacy NUL-separated MAR product strings are also accepted. |
| Content | File bytes addressed by MARItem intervals |
| Tail index | `index_length:u32`; repeated MARItem records: `offset:u32`, `length:u32`, `flags:u32`, NUL-terminated path |

The signed canonical byte stream is the parsed archive with every raw signature
payload removed while retaining the header, signature count/algorithm/length
framing, additional sections, content region, and index block.

## Detected conditions

- Declared `file_size` differs from the actual input length.
- `index_offset`, index length, or MARItem `offset + length` overflows uint64
  or points outside the input.
- File data intervals overlap each other.
- File data intervals overlap the header, signature block, additional
  sections, or index block.
- Signature count is zero.
- A signature algorithm ID is outside the gateway allow-list.
- The injected verifier is missing, throws, or rejects the canonical stream.
- An additional section `block_size` is smaller than its 8-byte header and would
  underflow payload-length subtraction or shift parsing.
- A path is empty, absolute (POSIX or Windows drive/root), contains a `..`
  component, contains an embedded NUL used for truncation smuggling, or
  normalizes to the same target as another entry.
- Truncated headers, paths without NUL terminators, truncated index/section/
  signature regions, and unexpected bytes after the tail index are reported.

Each finding contains a stable code, severity, human-readable message, byte
offset/length, involved path, related path/range, and optional details.
`DetectionReport::toJson()` provides a machine-readable report.

## API example

```cpp
#include "mar_detector/mar_detector.hpp"

using namespace mar_detector;

DetectionOptions options;
options.allowed_algorithm_ids = {kAlgorithmIdRsaPkcs1Sha256};
options.signature_verifier =
    [](const MarSignature& signature,
       const std::vector<std::uint8_t>& canonical_stream) -> bool {
  return gateway_crypto_verify(
      signature.algorithm_id,
      signature.signature.data(), signature.signature.size(),
      canonical_stream.data(), canonical_stream.size());
};

const DetectionReport report = detectMar(archive_bytes, options);
if (report.hasCriticalFinding()) {
  // Reject and persist report.toJson().
}
```

For structural scanning without a crypto callback, set
`options.verify_signatures = false`. The command-line tool uses this mode and
emits JSON.

## Build and test

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure

./build/mar_detector_tests
./build/mar_detect_cli /path/to/update.mar
```

The unit tests construct MAR archives in memory and use a deterministic
integrity-tag callback as a crypto-verifier test double. They specifically cover:

- Two file data intervals overlapping, plus item overlap with every structural
  region.
- A covered content byte being tampered and causing callback verification to
  fail; signature payload mutation does not change the canonical stream.
- Absolute paths, `..` traversal with `/` and `\`, embedded-NUL smuggling, and
  normalized duplicate paths.
- Declared-size mismatch, index/item bounds and overflow checks, additional
  section length underflow, zero signatures, and unauthorized algorithm IDs.

## Layout

- `include/mar_detector/mar_detector.hpp` — public C++17 API and report models.
- `src/mar_detector.cpp` — big-endian parser, checks, canonical stream, and JSON.
- `tests/test_mar_detector.cpp` — dependency-free unit tests and CTest entry.
- `tools/mar_detect_cli.cpp` — JSON structural scanner CLI.
