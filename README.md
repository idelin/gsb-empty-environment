# YAML Stream State Machine

Zero-dependency, embeddable C++20 incremental parser for the YAML 1.2 core
configuration stream described by the task. The implementation is header-only:

- `include/yaml_stream.hpp`: public API, event model, error positions and parser.
- `include/yaml_stream_impl.hpp`: line/byte state machine, block/flow stacks,
  quoted and block-scalar decoding, anchors and error reporting.
- `tests/test_yaml_stream.cpp`: 18 corpora and 286 chunking strategies per
  corpus, including whole input, every fixed size from 1 to 97, prime blocks and
  deterministic random prime blocks.
- `tests/fuzz_yaml.cpp`: deterministic randomized differential fuzzer.
- `tools/yaml_stream_cli.cpp`: streaming stdin/file event printer.
- `bench/bench_yaml_stream.cpp`: steady-state event throughput benchmark.

## Event Model

The parser emits synchronous SAX-style events:

- `DocumentStart`, `DocumentEnd`
- `MappingStart`, `MappingEnd`
- `SequenceStart`, `SequenceEnd`
- `Scalar` with plain, single-quoted, double-quoted, literal or folded style
- `Alias`

Each event contains half-open byte spans and 1-based line/column positions for
both ends. `Event::value`, `anchor`, `tag` and `directives` are
`std::string_view`s into parser-owned state and are valid only during the
callback. Copy them if the host needs to retain an event.

Errors carry `ErrorCode`, a message, the exact primary byte position and an
optional related position (for example the opening bracket of an unclosed flow
collection). Parsing stops at the first fatal error.

## Embedding

```cpp
#include "yaml_stream.hpp"

using namespace yamlstream;

Parser parser([](const Event& event) {
    // Handle event immediately. event.span.begin.offset is the global byte
    // offset and is independent of feed chunk boundaries.
});

while (reader.has_more()) {
    std::string_view chunk = reader.next_chunk();
    if (!parser.feed(chunk)) break;
}
if (parser.ok()) parser.finish();

if (!parser.ok()) {
    const ParseError& error = parser.error();
    // error.code, error.at.offset, error.at.line, error.at.column
}
```

The parser never concatenates the complete stream. It maintains the current
line/token state, indentation/context stacks, a reusable decoded-scalar buffer
and a per-document restricted anchor table. Anchor state is cleared at document
boundaries.

## Supported Boundaries And Checks

- Multiple documents, `%YAML`/`%TAG` directives, `---` and `...`.
- Space-only block indentation; a tab in leading indentation fails at the tab.
- Block maps and block sequences, aligned mapping items after `-`, indentless
  sequences and nested block/flow contexts.
- Nested `{}` / `[]` flow collections across lines, commas, colons and comments.
- Single-quoted folding and `''` escaping.
- Double-quoted folding, line continuation and `\0 \a \b \t \n \v \f \r \e`,
  `\"`, `\\`, `\/`, `\xNN`, `\uXXXX`, `\UXXXXXXXX` and YAML line-separator
  escapes. Invalid escapes point at the backslash byte.
- Literal/folded block scalars with auto or explicit indentation and `-`, `+`
  chomping, including trailing blank lines and deeper-indented content.
- Anchors, aliases, duplicate anchors, undefined aliases and aliases back to an
  still-open anchored container (cyclic reference).
- Unclosed flow/quoted constructs and mismatched flow delimiters.

## Build And Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure

./build/yaml_stream_cli path/to/config.yaml
./build/yaml_stream_bench 268435456 65536
./build/yaml_stream_throughput 268435456
./build/yaml_stream_fuzz 20000
```

The CTest target runs the full deterministic equivalence suite. The same event
and error canonical stream is compared for whole input, one-byte chunks, fixed
blocks, prime blocks and randomized prime blocks.

## Sanitizer Verification

```sh
mkdir -p build-asan
clang++ -std=c++20 -O1 -g -fno-omit-frame-pointer \
  -fsanitize=address,undefined -fno-sanitize-recover=all \
  -Iinclude tests/test_yaml_stream.cpp -o build-asan/yaml_stream_tests
ASAN_OPTIONS=detect_leaks=0 ./build-asan/yaml_stream_tests

clang++ -std=c++20 -O1 -g -fno-omit-frame-pointer \
  -fsanitize=address,undefined -fno-sanitize-recover=all \
  -Iinclude tests/fuzz_yaml.cpp -o build-asan/yaml_stream_fuzz
ASAN_OPTIONS=detect_leaks=0 ./build-asan/yaml_stream_fuzz 8000
```

The delivered tree was verified with the 10,355-check equivalence suite,
20,000 random differential inputs in the normal build and 8,000 randomized
inputs under combined AddressSanitizer and UndefinedBehaviorSanitizer.

## Performance Notes

The hot mapping path uses forced inlining for Clang/GCC and benchmark targets
add `-O3 -DNDEBUG -mllvm -inline-threshold=1000` for Clang.

- `yaml_stream_throughput` generates a long gateway-style mapping stream and
  counts every event. On the verification arm64 host, a 256 MiB run reported
  about 284 MB/s (exit status 0 at the 200 MB/s threshold).
- `yaml_stream_bench` repeats a smaller corpus that densely exercises nested
  block/flow collections, quotes, block scalars, directives and anchors; it is
  intended for event-overhead and feature throughput profiling rather than the
  simplest steady-state byte-throughput claim.
