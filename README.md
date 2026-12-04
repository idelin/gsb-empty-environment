# IPsec Replay Window and ESN Library

C++17, zero third-party dependencies implementation of:

- RFC 6479-style sliding anti-replay bitmap using a circular array of
  64-bit words.
- Configurable logical window widths from 64 through 65536 bits.
- RFC 4303 Appendix A low-32-bit to 64-bit ESN boundary inference.
- Explicit two-phase `Check` -> cryptographic authentication -> `Commit`
  pipeline so an unauthenticated high sequence cannot advance the window.
- Thread-safe shared/read checks and exclusive commits.

## Layout

- `include/ipsec_replay/replay_window.hpp` — `ReplayBitmap` core and
  thread-safe `ReplayWindow`.
- `src/replay_window.cpp` — circular bitmap check/commit and block clearing.
- `include/ipsec_replay/esn.hpp` — `InferEsn` and `EsnReplayWindow`.
- `src/esn.cpp` — RFC 4303 Appendix A subspace arithmetic and ESN wrapper.
- `tests/test_replay.cpp` — boundary, clearing, isolation, sanitizer and
  concurrency tests.

## Build and Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Both the library and test target are compiled with
`-Wall -Wextra -Wconversion -Werror`.

Sanitizer builds used during development:

```sh
cmake -S . -B build-asan \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer'
cmake --build build-asan --parallel
ASAN_OPTIONS=detect_leaks=0 ./build-asan/replay_tests

cmake -S . -B build-tsan \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS='-fsanitize=thread -g -O1'
cmake --build build-tsan --parallel
./build-tsan/replay_tests
```

## Usage

```cpp
#include "ipsec_replay/esn.hpp"

ipsec_replay::EsnReplayWindow window(1024);

const uint32_t wire_low = /* ESP Sequence Number field */;
ipsec_replay::EsnCheckResult check = window.CheckLow(wire_low);

if (!check.accepted()) {
    // Replay, too old, or illegal 0 / UINT64_MAX candidate.
    return reject_packet();
}

// Authenticate ESP using check.inference.sequence as the full 64-bit ESN,
// with the high 32 bits appended to the ICV input as required by RFC 4303.
if (!verify_esp_icv(packet, check.inference.sequence)) {
    return drop_packet(); // Check never mutated the window.
}

ipsec_replay::CommitResult commit = window.Commit(check);
if (!commit.committed) {
    // A concurrent duplicate or state advancement lost the commit race.
    return drop_packet();
}
```

For a raw 64-bit sequence number, use `ipsec_replay::ReplayWindow` directly:

```cpp
ipsec_replay::ReplayWindow window(4096);
auto check = window.Check(sequence64);
if (check.accepted() && authenticate(sequence64)) {
    window.Commit(check);
}
```

## Semantics

- A sequence greater than the current right edge is a read-only candidate;
  `Check` does not clear blocks or update `highest`.
- A late sequence is accepted only when `highest - sequence < window_bits`
  and its mapped bit is clear.
- Advancing less than one window clears only ring words entered by the new
  head; a jump of at least one window clears the complete bitmap.
- `InferEsn` implements the RFC 4303 Case A/Case B `Bl = Tl - W + 1`
  modulo `2^32` rules and selects `SeqH`, `SeqH - 1`, or `SeqH + 1`.
- Candidate full sequence `0` and `UINT64_MAX` are rejected by the ESN
  layer as illegal boundary values.
- `ReplayWindow` and `EsnReplayWindow` use `std::shared_mutex`; the
  lock-free `ReplayBitmap` is available for externally synchronized
  data-plane paths.

## Test Coverage

- Basic accept, replay, out-of-order commit and ticket rejection.
- Widths `64, 65, 127, 128, 129, 1024, 4096, 65536` with multi-wrap
  sequential windows and exact lower-bound rejection.
- Large jumps that clear all words and multi-block ring clearing.
- RFC 4303 cross-`2^32` interleaving around `0xFFFFFFFF` and `0x00000000`.
- Illegal ESN values `0` and `UINT64_MAX`.
- Failed mock authentication leaves head and bitmap unchanged.
- Concurrent unique workers, duplicate commit winners, reader/writer stress,
  and concurrent ESN boundary workers.
- Randomized reference-model comparison across multiple arbitrary widths.
