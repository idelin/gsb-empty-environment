# FLAC Stream Auditor

`flac_audit` is a dependency-free C++17 static library for offline validation
of untrusted native FLAC (RFC 9639) byte streams. It is intended for media
security gateways that must reject malformed metadata, unsafe seek tables,
invalid frame headers, corrupted CRCs, truncated frames, and unindexed trailing
data before handing audio to a decoder.

The implementation is self-contained: no FLAC library, codec, parser
generator, or third-party runtime dependency is used.

## Build

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

The static target is `flac_audit` with the alias
`flac_audit::flac_audit`. Warnings are enabled for Clang and GCC:

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## API

```cpp
#include "flac_audit/flac_audit.h"

std::vector<std::uint8_t> bytes = /* untrusted input */;

flac_audit::AuditReport report = flac_audit::audit_flac(bytes);
if (!report.ok()) {
    std::fprintf(stderr, "%s at byte %zu: %s\n",
                 flac_audit::status_message(report.status),
                 report.error_offset,
                 report.error_message.c_str());
}
```

`audit_flac` returns a structured report containing:

- `status`, `error_offset`, and `error_message`
- the parsed `StreamInfo`
- every metadata block span (`header_offset`, `payload_offset`, `type`,
  `is_last`, `length`)
- every `SEEKTABLE` point
- every frame span and decoded frame parameter
- metadata end and audio data offsets

The convenience overload `validate_flac(...)` returns only a boolean. The
`crc8(...)` and `crc16(...)` functions expose the FLAC CRC primitives
(polynomials `0x07` and `0x8005`, initial value zero, no final XOR).

`AuditOptions` controls resource limits and strictness. Defaults enforce frame
CRC and sequence checks, require frame parameters to match `STREAMINFO`, and
limit a picture to 100,000,000 pixels. The limits are adjustable before
auditing.

## Validation Coverage

### Container and metadata

- The first four bytes must be exactly `fLaC`; any leading `ID3` marker is
  rejected.
- Metadata headers are read as a strict big-endian chain until `is_last`.
- Only block types `0..6` are accepted. Type `127` and reserved types `7..126`
  are rejected.
- The first block must be `STREAMINFO` with an exact 34-byte payload.
- A second `STREAMINFO` or `SEEKTABLE` is rejected.
- `STREAMINFO` block-size, frame-size, sample-rate, channel-count, and bit-depth
  ranges are checked, including the required `[1, 655350]` sample-rate bound.
- Every block length is checked against the remaining input before access.

### Block internals

- `SEEKTABLE` must be a multiple of 18 bytes. Each entry is decoded as
  `(u64 sample_number, u64 stream_offset, u16 frame_samples)`.
- Non-placeholder seek points require strictly increasing sample numbers and
  stream offsets. Offsets and sample numbers must remain inside the declared
  audio area.
- `VORBIS_COMMENT` uses checked little-endian lengths for the vendor, comment
  count, and every comment. The block must be consumed exactly.
- `PICTURE` uses checked big-endian lengths for MIME, description, and image
  data. The sum must equal the block length, and width times height is limited.
- `APPLICATION` requires its four-byte identifier.
- `CUESHEET` track/index records and exact block consumption are validated.

### Frames

- The 14-bit sync pattern, reserved bit, blocking strategy, block-size code,
  sample-rate code, channel assignment, bit-depth code, and UTF-8-style
  frame/sample number are decoded.
- Reserved block-size, sample-rate, channel-assignment, and bit-depth encodings
  are rejected.
- The UTF-8-style integer decoder rejects invalid continuations, overlong
  forms, values wider than 36 bits, and illegal lead bytes.
- Frame-header CRC-8 is recomputed over the header up to the CRC byte.
- Subframes are traversed structurally: constant, verbatim, fixed predictor,
  and LPC, including Rice-coded and escaped residual partitions. This derives
  the exact frame boundary rather than trusting a byte scan for `0xFFF8`.
- Frame-footer CRC-16 is recomputed over the complete frame excluding the
  two-byte footer.
- Frames must remain contiguous in frame-number or sample-number order, match
  `STREAMINFO`, and consume exactly the declared total sample count.
- Truncated frames, bad padding, malformed residuals, and trailing bytes that
  cannot form a complete next frame cause validation failure.

## Test Suite

The unit tests construct valid native FLAC streams and cover:

- fixed-block and variable-block streams
- metadata plus constant, verbatim, fixed-predictor, and LPC/Rice subframes
- metadata and frame CRC-8/CRC-16 validation
- duplicate `STREAMINFO` and `SEEKTABLE`
- reserved/invalid metadata block types
- unsorted and out-of-range `SEEKTABLE` entries
- `VORBIS_COMMENT` and `PICTURE` internal length overflow
- `PICTURE` pixel-count limits
- reserved and invalid frame-header encodings
- malformed UTF-8 frame numbers
- CRC-8/CRC-16 tampering, truncation, and trailing polyglot bytes
- smaller legal final frames

Run the tests through CTest as shown above. The tests are also suitable for
ASan/UBSan builds.
