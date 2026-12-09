# GRIB2 Streaming Parser

A C++20, embeddable, push-style parser for sequential WMO GRIB2 Edition 2 byte streams.
It consumes arbitrary byte fragments, does not seek, and never buffers a complete GRIB2
message before decoding.

## Capabilities

- Incremental `feed(const uint8_t*, size_t)` / `feed(std::span<const uint8_t>)` API.
- Chunk-independent events, absolute offsets, decoded indices and `float` values.
- Section 0 validation for `GRIB`, edition 2 and the 64-bit total length.
- Section headers for sections 1–7, including offset and declared length.
- Section 1 identification metadata.
- Section 3 Grid Definition Template 3.0 (`Ni`, `Nj`, coordinates, increments, scanning mode)
  and raw template capture for other grid templates.
- Section 4 Product Definition Template 4.0 (parameter, forecast time, fixed surfaces) and raw
  template capture for other product templates.
- Section 5 Data Representation Template 5.0 simple packing: IEEE-754 reference value, signed
  binary/decimal scale factors, and MSB-first packed widths from 1 through 64 bits.
- Section 6 bitmap states:
  - `0`: embedded bitmap;
  - `254`: reuse the previous embedded bitmap in the same message;
  - `255`: no bitmap.
- Bitmap-to-grid-index mapping for non-byte-aligned Section 7 payloads.
- Legal repeated sequences `2..7`, `3..7`, and `4..7`; a repeated `4..7` group reuses the
  preceding Section 3 grid definition.
- Concatenated GRIB2 messages in one stream.
- Precise `GribError{code, offset, related_offset, message}` reporting. `offset` is a zero-based
  absolute stream offset and points at the first byte where validation fails or at the first
  missing byte for truncation.
- No message-wide accumulation. The hot path uses bounded input blocks, a fixed-size value batch,
  small metadata structures, and only the active compact bitmap.

## Layout

- `include/grib2/stream_parser.hpp` — public C++20 API and observer interfaces.
- `src/grib2_stream.cpp` — streaming state machine, GRIB2 field decoding and bit unpacker.
- `examples/stream_example.cpp` — minimal file/chunk embedding example.
- `tools/grib2_cli.cpp` — file summary, JSON error output and synthetic sample generator.
- `tools/grib2_bench.cpp` — repeatable throughput benchmark with count/checksum sinks.
- `tests/grib2_stream_test.cpp` — self-contained GRIB2 builder, chunk-equivalence, bitmap,
  error-offset, sanitizer and mutation-fuzz tests.

## Build And Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The test executable is also built as `build/grib2_stream_tests`.

## Embedding

```cpp
#include "grib2/stream_parser.hpp"

class HostObserver : public grib2::EventObserver {
public:
    void on_message_begin(const grib2::MessageBeginInfo& info) override;
    void on_section_header(const grib2::SectionInfo& section) override;
    void on_grid_definition(const grib2::GridDefinitionInfo& grid,
                            const grib2::SectionInfo& section) override;
    void on_product_definition(const grib2::ProductDefinitionInfo& product,
                               const grib2::SectionInfo& section) override;
    void on_data_representation(const grib2::DataRepresentationInfo& representation,
                                const grib2::SectionInfo& section) override;
    void on_bitmap(const grib2::BitmapInfo& bitmap,
                   const grib2::SectionInfo& section) override;
    void on_grid_values(const grib2::GridValueBatch& batch) override;
    void on_message_end(const grib2::MessageEndInfo& info) override;
};

HostObserver observer;
grib2::Grib2StreamParser parser(&observer);

std::vector<std::uint8_t> chunk(64U * 1024U);
while (read_more(chunk)) {
    if (auto error = parser.feed(chunk.data(), bytes_read)) {
        // error.code / error.offset identify the exact failure.
        break;
    }
}
if (!parser.failed()) {
    auto error = parser.finish();
}
```

`GridValueBatch::contiguous_indices` is true for ordinary unbitmaped data; in that case
`grid_index(i) == first_grid_index + i`. For bitmap data, `grid_indices` contains the mapped
global grid positions and `contiguous_indices` is false.

## Command-Line Tools

Generate a deterministic synthetic stream:

```sh
build/grib2_cli generate sample.grib2 --messages=64 --points=1000000 --width=16
```

Parse a file with arbitrary host read chunk size:

```sh
build/grib2_cli summary sample.grib2 --chunk=65536
build/grib2_example sample.grib2 65536
build/grib2_bench sample.grib2 --chunk=1048576 --repeats=5
```

Malformed input is reported as a JSON object on stderr with `error_code` and `offset`; the CLI
returns status 2 and does not continue parsing.

## Verified Behavior

- The test suite builds valid GRIB2 messages with widths including 1, 2, 3, 7, 8, 12, 13, 16,
  24 and 31 bits, embedded/reused/absent bitmaps, repeated `4..7` groups and repeated `2..7`
  sequences.
- The same generated stream is compared as one read, fixed chunks from 1 through 65536 bytes, and
  32 deterministic random chunk plans. Event traces, batch boundaries, indices and decoded float
  bits are identical.
- Exact bitmap mapping is checked for a non-byte-aligned 3-bit payload crossing byte boundaries.
- Error tests cover bad magic at offset 0/2, unsupported edition, corrupt `7777`, declared
  length/terminator disagreement, illegal section order, missing previous bitmap and truncated
  payload offsets, in both whole and byte-at-a-time delivery.
- A 500-case deterministic mutation/truncation fuzz run completes without a crash; the test binary
  is clean under AddressSanitizer and UndefinedBehaviorSanitizer.
- On the local Apple Silicon Release build, a 128,011,456-byte stream of 64 messages with
  1,000,000 points and 16-bit values ran at roughly 320–350 MiB/s in the benchmark sink and the
  CLI reported peak RSS around 2–3 MiB for the parser process.

The decoder intentionally rejects unsupported compression templates such as PNG/JPEG2000 rather
than producing unverified values. The implemented bit-packing path is Template 5.0 as specified
for the streaming use case.
