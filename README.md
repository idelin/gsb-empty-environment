# Hessian 2.0 Streaming Parser for C++20

A small, embeddable, push-driven Hessian 2.0 parser for multi-gigabyte feature
streams. It accepts arbitrary byte fragmentation, emits protocol events without
building an object graph, and reports the first offending global byte offset.

The implementation is C++20, uses only the standard library, and builds as a
static library plus optional test, fuzz, benchmark, and dump executables.

## Supported wire forms

- `null`, `true`, `false`
- 32-bit `int`: direct, 2/3-byte compact forms, and `I`
- 64-bit `long`: direct, 2/3-byte compact forms, `0x59` int32 form, and `L`
- IEEE-754 `double`: `D`, zero/one, signed byte/short, and millisecond compact
- Dates: `J` milliseconds and `K` minute resolution
- UTF-8 strings: direct/short lengths and `R`/`S` chunks. Chunk lengths are
  interpreted as UTF-16 code units, with incremental UTF-8 and surrogate-pair
  validation
- Binary data: direct/short lengths and `A`/`B` chunks with byte lengths
- Lists: typed/untyped variable `Z` lists, `V` fixed typed lists, `0x58`
  fixed untyped lists, and `0x70..0x7F` compact fixed lists
- Maps: typed `M ... Z` and untyped `H ... Z`
- Class definitions `C`, class references in `O <int>` and `0x60..0x6F`
- Object instances with positional fields and `ObjectBegin`/`ObjectEnd`
- Object/list/map references `Q <int>`

Reference IDs are assigned when a list, map, or object header is complete and
before its children are parsed. This makes circular and forward-reference
numbering identical for one-shot and fragmented input.

## Event model

`hessian2::StreamParser` delivers `hessian2::Event` values through an
`EventSink`. Every event carries global stream offsets:

- `start`: offset of the first byte of the construct
- `end`: offset immediately after the construct
- `data_offset`: payload offset for strings/binary/chunks

String and byte views in an event point into parser-owned buffers and are valid
only during the callback. Copy them if the consumer needs retention.

The parser emits chunk events for each Hessian `R`/`S` or `A`/`B` frame; it
does not concatenate multi-gigabyte values. Container and object end events are
also emitted so a host can build its own bounded routing state if desired.

By default, class and reference tables are reset when one complete top-level
root value ends. This supports both one large Hessian document and a
concatenated sequence of independently serialized roots. Set
`Options::reset_tables_per_root = false` for one table scope across the whole
feed.

## Embedding example

```cpp
#include "hessian2/stream.hpp"

using namespace hessian2;

int main() {
  CallbackSink sink([](const Event& event) {
    // Handle EventKind and copy any std::string_view / std::span payload.
  });

  Options options;  // Bounds nesting, class schema, and header allocation.
  StreamParser parser(sink, options);

  while (auto chunk = read_next_transport_chunk()) {
    if (parser.feed(chunk.data(), chunk.size()) == FeedStatus::Error) {
      const Error& error = parser.error();
      // error.code, error.offset, error.message identify the first bad byte.
      return 1;
    }
  }

  if (!parser.finish()) {
    const Error& error = parser.error();
    return 1;
  }
}
```

`feed()` returns `FeedStatus::Ok` when the current bytes are accepted; an
incomplete construct is retained internally and is not an error until
`finish()` is called at end of stream. After any error the parser is failed
closed; further input does not resume parsing.

## Error reporting

Errors use `ErrorCode` values including `IllegalTag`, `InvalidEncoding`,
`InvalidUtf8`, `InvalidChunkLength`, `InvalidChunkSequence`,
`UnterminatedChunk`, `ReferenceOutOfRange`, `ClassReferenceOutOfRange`,
`NestingLimit`, `ClassFieldLimit`, `ClassTableLimit`, `HeaderTooLarge`, and
`Truncated`.

For an illegal byte, `Error::offset` is the absolute offset of that byte. For
a semantic reference/class error it is the start of the `Q`/`O`/compact object
construct. For a truncated final construct it is the end-of-input boundary,
i.e. the offset of the first missing byte.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The CTest suite includes:

- Hand-encoded vectors for every scalar and compact numeric/double form
- Exact offset and value checks for strings, R/S text, and A/B binary chunks
- A rich stream covering classes, objects, maps, lists, references, cycles,
  multibyte text, and chunked payloads
- Whole-buffer versus one-byte-at-a-time and deterministic random chunk traces
- A two-chunk cut at every boundary of the rich stream
- Error offset/category cases and every prefix of the rich stream
- A 30,000-iteration deterministic random-byte fuzz target

Sanitizer verification was run with:

```sh
clang++ -std=c++20 -O1 -g -fsanitize=address,undefined \
  -fno-omit-frame-pointer -Iinclude \
  tests/test_stream.cpp src/stream.cpp -o build/hessian_tests_san
ASAN_OPTIONS=detect_leaks=0 ./build/hessian_tests_san
```

The same test and fuzz binaries also pass under AddressSanitizer plus
UndefinedBehaviorSanitizer.

## Command-line tools

```sh
build-cmake-default/hessian_dump --chunk=65536 input.hessian
build-cmake-default/hessian_dump --stats input.hessian

build-cmake-default/hessian_bench --blocks=1024 --chunk=65536
build-cmake-default/hessian_bench --blocks=4096 --chunk=65536
```

`hessian-dump` reads a file or stdin and prints one event per line with global
offsets and decoded values. `hessian-bench` generates a repeatable ~1 MiB root
block containing scalar records, a class/object, a 256 KiB chunked binary
payload, and a 96 KiB chunked ASCII payload.

Measured in this workspace on Apple Silicon with Apple Clang 21 and Release
flags:

- `--blocks=1024`: about 1.10 GB, roughly 366-401 MB/s depending on run noise
- `--blocks=4096`: 4,412,784,640 bytes, 10.23 s, about 431 MB/s
- Peak/current resident size reported by the benchmark: about 5.0 MiB

The parser itself does not retain decoded values or a reference object graph.
Its steady-state memory consists of a small input staging buffer, at most one
Hessian chunk payload (under about 200 KiB for 16-bit text code-unit framing or
64 KiB for binary), bounded schema metadata, and the explicit container stack.

## Layout

- `include/hessian2/stream.hpp`: public C++20 API and event/error types
- `src/stream.cpp`: explicit resumable state machine and wire decoders
- `tests/test_stream.cpp`: correctness and fragmentation equivalence tests
- `tests/fuzz_random.cpp`: deterministic randomized safety harness
- `bench/bench_stream.cpp`: throughput and resident-memory benchmark
- `tools/hessian_dump.cpp`: streaming event dump CLI
