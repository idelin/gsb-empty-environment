# mxf_klv

Zero-third-party C++20 streaming decoder for continuous SMPTE ST 336 KLV
and SMPTE ST 377/ST 379 MXF-style binary streams.

The library is designed for gateway/QC pipelines that must process tens of
gibibytes without buffering a whole KLV value or losing synchronization after
a corrupt frame.

## Features

- Incremental parsing across arbitrary `feed()` chunk boundaries.
- 16-byte universal labels with SMPTE prefix validation.
- BER length decoding:
  - short form (`0x00`–`0x7F`);
  - long form (`0x81`…`0x88` followed by big-endian bytes);
  - non-deterministic/indefinite form (`0x80`) with BER End-of-Contents
    (`00 00`) and partition-header resynchronization.
- Identification and event metadata for:
  - Header/Body/Footer/Generic Stream Partition Packs and partition status;
  - Primer Pack (`...01 01 00` local-tag mapping pack);
  - generic MXF Local Sets and incremental two-byte tag/length/value pairs;
  - SMPTE and Interop KLV Fill Items;
  - Random Index Packs;
  - essence elements and common MXF metadata/system/encrypted keys.
- Large values are forwarded as canonical bounded chunks. The parser keeps
  only a 64 KiB reblock buffer by default; it never allocates or stores a
  complete multi-gibibyte value.
- Deterministic event traces independent of input fragmentation when the
  same `Config` is used.
- Distinguishes an empty stream, a valid zero-length value/item, and a
  truncated stream.
- Reports exact absolute offsets for:
  - illegal key prefix;
  - BER continuation-count/length-byte out of range;
  - local tag/length truncation or declared value exceeding the local set;
  - unclosed indefinite blocks;
  - truncated key/length/value at EOF.
- After a framing error, scans chunk-safely for the next legal partition
  key and emits a `Recovery` event followed by that partition's events.
- CMake target `mxf_klv::mxf_klv`, installed package config, tests, CLI,
  throughput benchmark, and downstream `find_package` example.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The default build produces:

- `build/libmxf_klv.a` — static library;
- `build/mxf_klv_tests` — 405 deterministic assertions/checks;
- `build/mxf_klv_chunk_fuzz` — randomized whole-vs-chunked equivalence;
- `build/mxf_klv_inspect` — text/JSONL streaming inspector;
- `build/mxf_klv_bench` — single-core throughput benchmark.
- `build/mxf_klv_example` — minimal file streaming example.

On the provided macOS/Apple Clang environment, CMake prefers the working
Command Line Tools `ar` when `/usr/bin/ar` is the Xcode-select shim.

## CMake integration

Use the repository directly from another CMake project:

```cmake
add_subdirectory(path/to/mxf-klv)
target_link_libraries(my_gateway PRIVATE mxf_klv::mxf_klv)
```

Or install and use the package:

```sh
cmake --install build --prefix /path/to/mxf-klv-install
```

```cmake
find_package(mxf_klv 1.0 REQUIRED)
target_link_libraries(my_gateway PRIVATE mxf_klv::mxf_klv)
```

A complete downstream example is in `examples/CMakeLists.txt` and
`examples/stream_decode.cpp`.

## Streaming API

```cpp
#include "mxf_klv/mxf_klv.hpp"

class MyListener : public mxf_klv::EventListener {
public:
    void on_event(const mxf_klv::Event& event) override {
        switch (event.type) {
        case mxf_klv::Event::Type::ItemStart:
            // event.key, event.item, event.partition, event.length, ...
            break;
        case mxf_klv::Event::Type::PayloadChunk:
            // event.data is valid only for this callback.
            // It is a canonical <= config.payload_block_size chunk.
            write_essence_chunk(event.offset, event.data);
            break;
        case mxf_klv::Event::Type::LocalTagStart:
            // event.local_tag, event.tag_offset, event.length
            break;
        case mxf_klv::Event::Type::LocalValueChunk:
            // Tag value bytes, without buffering the whole tag value.
            break;
        case mxf_klv::Event::Type::Error:
            // event.error.code and event.error.offset are exact offsets.
            break;
        default:
            break;
        }
    }
};

MyListener listener;
mxf_klv::Config config; // defaults are suitable for MXF KLV
mxf_klv::Parser parser(listener, config);

for (std::span<const std::uint8_t> chunk : incoming_chunks) {
    parser.feed(chunk); // any size, including 1 byte
}
parser.finish(); // reports EOF truncation if needed
```

`Event::data` is a `std::span` into either the caller's current feed buffer
or the parser's small reblock buffer. Consumers must process or copy it
synchronously inside `on_event`.

For tests and offline tools, `mxf_klv/recording_listener.hpp` provides
`RecordingListener`, which copies event metadata and payload bytes. It is
intended for small streams/tests; production gateways should use a streaming
listener and must not record complete multi-GB payloads.

## Event fragmentation contract

Payload events are reblocked to `Config::payload_block_size` (default
64 KiB, internally capped at 1 MiB). Therefore changing the sizes of
`Parser::feed()` calls does not change logical event offsets, chunk indices,
chunk boundaries, tags, error offsets, or ordering. The unit and randomized
tests compare a whole-input trace against byte-wise and random-sized feeds.

For valid definite KLV values, canonical chunks are full configured blocks
followed by one final remainder. Local tag values use the same rule per tag.

## Error offsets and recovery

`ErrorInfo::offset` identifies the first byte of the malformed construct:

| Condition | `offset` | `detail_offset` |
|---|---|---|
| Bad universal-label prefix | Start of the 16-byte key | Expected prefix end |
| BER continuation count > 8 | First length byte | Current length byte |
| Local pair length exceeds local set | Local BER length field | Outer value end |
| Truncated key/length/value | Start of incomplete construct | EOF offset |
| Unclosed indefinite block | `0x80` length byte | EOF or recovered partition offset |

When `Config::recover_at_partition` is enabled, the parser enters a
chunk-safe sliding-window scan and resumes at the next recognized partition
pack key with a decodable BER length. A `Recovery` event contains the exact
resynchronization offset and key. Set `recover_at_partition = false` to
stop after the first error.

Indefinite `0x80` blocks are accepted in two ways:

1. A BER End-of-Contents pair `00 00` closes the block normally; the marker
   is not included in payload events.
2. If a legal partition header appears before EOC, the block is reported as
   unclosed and the parser resynchronizes at that partition header.

At EOF without an EOC or later partition, `UnclosedIndefiniteBlock` is
emitted with the indefinite length-field offset and the EOF detail offset.

## Command line

```sh
# Human-readable event stream
./build/mxf_klv_inspect --feed-size 1M input.mxf

# JSONL for gateway logging/QC
./build/mxf_klv_inspect --json --feed-size 64K input.mxf > events.jsonl

# Feed exactly one byte at a time (diagnostic fragmentation check)
./build/mxf_klv_inspect --feed-size 1 input.mxf

# Decode a file through the convenience API
./build/mxf_klv_example input.mxf
```

The inspector computes a FNV-1a-64 hash over every forwarded payload/data
chunk. It exits `0` for a clean stream, `2` when parse errors were reported,
and `1` for usage/I/O failure.

## Performance and memory

The benchmark feeds one large KLV essence item with a 1 MiB reusable input
block and a checksum listener that reads every payload byte:

```sh
./build/mxf_klv_bench --bytes 1G --feed-size 1M --block-size 64K
```

Observed in this container on Apple Silicon with Release `-O3` and the
FNV-1a consumer:

- approximately `417–494 MiB/s` (`437–494 MB/s` decimal) for repeated 1 GiB
  runs;
- process maximum resident set size reported by `getrusage` around
  `2.6 MiB`;
- parser-owned hot buffers are the 64 KiB canonical block plus fixed-size
  key/BER/local-header storage.

The library itself performs no payload copies on aligned full canonical
blocks and uses no dynamic buffer proportional to KLV value length. Actual
throughput depends on the listener, storage, CPU frequency, and chunk size.

## Layout

- `include/mxf_klv/mxf_klv.hpp` — public C++20 API and event model.
- `include/mxf_klv/recording_listener.hpp` — test/diagnostic trace collector.
- `src/mxf_klv.cpp` — state machine, BER, local sets, recovery, file I/O.
- `tests/test_mxf_klv.cpp` — deterministic unit and offset/equivalence tests.
- `tests/fuzz_chunk_equivalence.cpp` — randomized whole/chunked differential.
- `tools/mxf_klv_inspect.cpp` — CLI inspector.
- `bench/mxf_klv_bench.cpp` — throughput/RSS benchmark.
- `examples/` — installed-package integration example.
- `cmake/mxf_klvConfig.cmake.in` — CMake package configuration.

## Scope

This is a framing/KLV and MXF structure decoder, not a full SMPTE ST 377
metadata schema interpreter or essence codec. It identifies the required
packs/items and decodes generic local tag/value framing; typed MXF property
semantics and audio/video compression remain opaque payload bytes.
