# GSB Arrow IPC Stream Parser

A zero-third-party-dependency, embeddable C++20 streaming parser for the
Apache Arrow IPC encapsulated stream format. It accepts arbitrary byte slices
and individual bytes, reassembles only the current framing/metadata/body, and
emits schema, record-batch column views, dictionary update events, and EOS.

The implementation is intended for ingestion hosts that must not buffer a
multi-gigabyte Arrow stream as one contiguous blob.

## Guarantees

- Feed one byte, fixed slices, random slices, or the whole stream; event order,
  column bytes, and absolute stream offsets are identical.
- Handles `0xFFFFFFFF` continuation markers, signed 4-byte metadata lengths,
  FlatBuffers metadata, 8-byte metadata/body alignment padding, and the
  `0xFFFFFFFF 0x00000000` EOS marker.
- Validates FlatBuffers tables/vectors/strings, frame boundaries, padding,
  buffer ranges, dictionary declarations, and dictionary layout before use.
- On the first unacceptable byte, `StreamParser::feed` or `finish` returns
  `false` and `StreamParser::error()` contains an `ErrorCode` and zero-based
  absolute byte offset.
- Borrowed `std::span` payload views are valid during the synchronous sink
  callback. `RecordingSink` copies events and payloads for tests and small
  utilities.
- The parser releases each current batch body after its callback. Long-running
  memory is bounded by current metadata/batch buffers plus the active dictionary
  state owned by `DictionaryRegistry`; historical payloads are not accumulated.
- Dictionary IDs are resolved through the schema. A non-delta dictionary batch
  replaces the active dictionary; a delta appends and rebases variable-length
  offsets. This prevents index mappings from surviving a reset into stale slots.

Compressed batches and non-stream Arrow file magic/footers are explicitly not
supported in this initial library. Tensor/SparseTensor messages and big-endian
streams are rejected with a precise error category.

## Layout

- `include/arrow_ipc/stream_parser.hpp`: public C++20 API and event types.
- `src/flatbuffer_reader.hpp`: bounds-checked minimal FlatBuffers reader.
- `src/arrow_metadata.*`: Arrow `Message`, `Schema`, `Field`,
  `RecordBatch`, and `DictionaryBatch` decoding.
- `src/stream_parser.cpp`: incremental framing state machine and event dispatch.
- `src/dictionary_registry.cpp`: reset/delta dictionary merge semantics.
- `tests/arrow_fixture_writer.hpp`: dependency-free Arrow IPC/FlatBuffer writer
  used by tests and benchmarks.
- `tests/test_stream_parser.cpp`: API, offset, split-equivalence, dictionary,
  and malformed-frame tests.
- `tests/fuzz_stress.cpp`: deterministic large-scale random valid/mutated
  stream stress harness.
- `tests/libfuzzer_stream.cpp`: libFuzzer entry plus standalone file/random mode.
- `bench/throughput.cpp`: single-core parsing throughput benchmark.
- `tools/long_running.cpp`: repeated multi-gigabyte same-parser memory check.

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The project uses only the C++ standard library. It builds with Apple Clang and
GCC/Clang on Linux/macOS. On the provided macOS toolchain, CMake automatically
prefers `/Library/Developer/CommandLineTools/usr/bin/ar` when the default
`/usr/bin/ar` Xcode shim is unusable.

## Usage

```cpp
#include "arrow_ipc/stream_parser.hpp"

using namespace gsb::arrow_ipc;

class IngestSink : public EventSink {
public:
  void on_schema(const SchemaInfo& schema) override {
    // Store schema metadata as needed. schema.fields contains nested fields,
    // Arrow types, nullable flags, and dictionary IDs/index types.
  }

  void on_record_batch(const RecordBatchInfo& batch) override {
    for (const BufferView& buffer : batch.buffer_views) {
      // buffer.bytes points into the parser-owned current batch body and is
      // valid only for this callback. buffer.stream_offset is the absolute
      // stream offset of this buffer payload.
    }
  }

  void on_dictionary_batch(const DictionaryEvent& event) override {
    // The parser updates parser.dictionaries() before invoking this callback
    // when ParserOptions::track_dictionaries is true.
  }

  void on_stream_end(const StreamEndInfo& end) override {
    // end.offset is the absolute offset of the EOS continuation marker.
  }
};

StreamParser parser(&sink);
for (std::vector<std::byte> chunk : network_chunks) {
  if (!parser.feed(chunk)) {
    const ParseError& error = parser.error();
    // error.code, error.offset, and error.message identify the first violation.
    break;
  }
}
if (!parser.finish()) {
  // Truncated header/metadata/padding/body at EOF.
}

if (const DictionarySnapshot* dictionary = parser.dictionaries().find(7)) {
  // dictionary->offsets and dictionary->values contain the merged current
  // dictionary after reset and delta application.
}
```

For byte-by-byte feeding, call `parser.feed_byte(value)` or
`parser.feed(std::span<const std::byte>(&value, 1))`. Empty chunks are no-ops.

## Error model

`ParseError::offset` is a zero-based byte offset in the concatenated input
byte stream. For truncation it is the position at which the next required byte
would begin. For structural metadata errors it points at the offending field or
descriptor; for buffer-range errors it points at the invalid `Buffer` descriptor.

Common categories include:

- `truncated_header`, `bad_continuation`, `invalid_metadata_length`
- `truncated_metadata`, `bad_flatbuffer`, `invalid_schema`
- `truncated_alignment_padding`, `invalid_alignment_padding`
- `truncated_body`, `buffer_out_of_range`, `invalid_record_batch`
- `invalid_dictionary`, `undeclared_dictionary`,
  `dictionary_delta_without_base`, `invalid_dictionary_layout`
- `unsupported_compression`, `unsupported_message`, `stream_ended`,
  `trailing_bytes_after_end`

## Validation

The following checks are part of the repository or were run in the development
environment (Apple Clang 21, arm64, C++20):

- `arrow_ipc_tests`: 8 focused test groups covering all split strategies,
  byte-at-a-time feeding, exact offsets, schema/data equality, dictionary
  reset/delta/reset behavior, and malformed frames.
- `ctest`: unit and deterministic random stress pass in Debug and Release.
- Sanitizers:

  ```sh
  cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
    -DARROW_IPC_ENABLE_SANITIZERS=ON
  cmake --build build-asan -j
  ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 \
  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  ctest --test-dir build-asan --output-on-failure
  ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 \
  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  ARROW_IPC_STRESS_ITERATIONS=20000 ./build-asan/arrow_ipc_stress
  ```

  The 20,000-iteration stress run parses a generated valid stream under a
  random split, applies three mutations per stream, and parses random bytes;
  it completed with AddressSanitizer and UndefinedBehaviorSanitizer enabled and
  no sanitizer report.
- Throughput:

  ```sh
  ./build/arrow_ipc_bench --iterations 3
  ```

  On the development machine the 121 MiB mixed `int64`/UTF-8 benchmark
  reported a best rate well above the 300 MB/s target (multiple GB/s in this
  optimized local run).
- Long-run memory check:

  ```sh
  ./build/arrow_ipc_long_run --passes 64
  ```

  The default run parses about 2 GB of input through one reused parser instance;
  reported `ru_maxrss` remained around 65 MiB including the 31 MiB generated
  base stream.

The bundled writer is a test fixture, not a dependency of `libarrow_ipc_stream`.
It constructs the same framed FlatBuffers layout used by the parser and enables
deterministic differential/split testing without network access or PyArrow.
