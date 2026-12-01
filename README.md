# h2guard

`h2guard` is a header-only, zero-dependency C++17 verification library for
edge HTTP/2 data planes. It consumes raw client TCP byte streams and validates
RFC 9113 frame/state-machine behavior together with RFC 7541 HPACK blocks.

The library is intended to sit in front of or inside an HTTP/2 proxy core. A
failed `Result` identifies the protocol/security rule and stream offset; the
proxy should close the connection (and may send `GOAWAY` or per-stream
`RST_STREAM` using its existing frame writer).

## Components

- `include/h2guard/h2guard.hpp`: single umbrella include.
- `include/h2guard/connection_guard.hpp`: client preface, 9-byte frame header,
  streaming reassembly, frame dispatch and RFC 9113 stream state tracking.
- `include/h2guard/hpack_decoder.hpp`: all 61 static entries, FIFO dynamic
  table, prefix integers, full RFC 7541 Appendix B Huffman trie and HPACK
  representations.
- `include/h2guard/header_validation.hpp`: pseudo-header ordering/duplicates,
  lowercase names, hop-by-hop headers, `TE`, and CR/LF/NUL checks.
- `include/h2guard/rapid_reset.hpp`: injectable-clock sliding-window RST rate
  and zero-response reset ratio detector.
- `tests/test_h2guard.cpp`: dependency-free assertions and attack vectors.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The test target is compiled with:

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror -Wpedantic
```

The header also compiles cleanly with the required flags without
`-Wpedantic`.

## Basic usage

```cpp
#include "h2guard/h2guard.hpp"

h2guard::Limits limits;
limits.max_consecutive_continuations = 16;
limits.max_header_block_bytes = 256 * 1024;
limits.rst.max_rst_in_window = 64;
limits.rst.min_rst_for_ratio = 8;
limits.rst.max_zero_response_ratio = 0.5;

h2guard::ConnectionGuard guard(limits);

// now_ms is supplied by the caller for deterministic tests and sliding windows.
h2guard::Result result = guard.feed(tcp_bytes, tcp_length, now_ms);
if (!result.ok()) {
    // result.error().code, .message, .stream_id and .offset are available.
    return close_connection();
}

for (const h2guard::Event& event : guard.events()) {
    switch (event.type) {
    case h2guard::EventType::Headers:
        for (const h2guard::HeaderField& header : event.headers) {
            // Forward validated headers to the upstream.
        }
        break;
    case h2guard::EventType::RstStream:
        break;
    default:
        break;
    }
}
guard.clear_events();
```

For production Rapid Reset ratio accounting, the proxy should report observed
response progress because the parser above receives the client-to-proxy
direction:

```cpp
guard.note_response_started(stream_id); // first response headers
guard.note_response_finished(stream_id); // terminal response frame
```

In standalone attack feeds without response hooks, every reset is treated as
zero-response, which is the conservative fail-closed behavior.

## Enforced checks

- Exact 24-byte HTTP/2 client connection preface.
- 24-bit length, type, flags, reserved R bit and 31-bit StreamID decoding.
- Odd, nonzero and monotonically increasing client stream IDs for new streams.
- `HEADERS`/`CONTINUATION` contiguity, same stream requirement and rejection of
  interleaved frames.
- Configurable consecutive `CONTINUATION` count and assembled header-block byte
  limits for CONTINUATION Flood protection.
- `WINDOW_UPDATE` zero increment and 31-bit overflow/reserved-bit rejection.
- Stream phases `idle`, `open`, `half-closed` and `closed`, including RST on
  idle/closed streams and DATA after END_STREAM.
- Complete HPACK static table, dynamic-index bounds, FIFO eviction, prefix
  integers and canonical Huffman decoding.
- Huffman padding must be zero to seven one-bits; incomplete/non-one padding
  and the EOS symbol are rejected.
- Dynamic table size updates must be at the start of a header block and within
  the negotiated/local `SETTINGS_HEADER_TABLE_SIZE` policy.
- Header count, decoded byte and expansion-ratio limits for HPACK Bomb
  mitigation.
- Request pseudo-header presence/order/duplication, lowercase names, forbidden
  hop-by-hop fields, restricted `TE`, and CR/LF/NUL/control-octet injection.
- Sliding-window `RST_STREAM` rate and zero-response reset ratio blocking for
  CVE-2023-44487-style attacks.

All limits are exposed through `h2guard::Limits`; defaults are conservative
enough for tests while remaining tunable for a deployment's traffic profile.
