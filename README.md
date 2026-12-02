# RAID-5 Stripe Cache and Write-Hole Journal Engine

A dependency-free C++17 embeddable RAID-5 engine for block-storage controllers.
It provides per-stripe concurrent cache state machines, automatic RMW/RCW
selection, write-ahead stripe journaling, simulated power-loss replay, degraded
reads/writes, and online full-member reconstruction.

## Build and Test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j2
ctest --test-dir build --output-on-failure
./build/raid5_tests
```

The test binary is also registered with CTest as `raid5_journal_tests`.

Sanitizer builds used during development:

```bash
cmake -S . -B build-san -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'
cmake --build build-san -j2
ASAN_OPTIONS=detect_leaks=0 ./build-san/raid5_tests

cmake -S . -B build-tsan -DCMAKE_CXX_FLAGS='-fsanitize=thread -g' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=thread'
cmake --build build-tsan -j2
./build-tsan/raid5_tests
```

## Layout

- `include/raid5/types.hpp`: geometry, rotating RAID-5 parity placement, XOR helpers.
- `include/raid5/block_device.hpp`: `BlockDevice` interface and thread-safe `MemoryBlockDevice`.
- `include/raid5/journal.hpp`, `src/raid5/journal.cpp`: checksummed binary journal frames, checkpoint and tail repair.
- `include/raid5/stripe_cache.hpp`: per-stripe `Clean/Dirty/Flushing` state and coalescing map.
- `include/raid5/raid5_array.hpp`, `src/raid5/raid5_array.cpp`: RMW/RCW planning, commit ordering, recovery, degraded I/O and rebuild.
- `include/raid5/crash.hpp`: deterministic crash plans and byte-level partial-write injection.
- `tests/test_raid5.cpp`: byte-for-byte verification and crash/rebuild matrix.

## Data Model

The default geometry is four data members plus one rotating parity member,
4096-byte blocks and one block per chunk. `RaidConfig` also supports multiple
blocks per chunk and arbitrary stripe counts.

For stripe `s`, parity is placed at member `s % member_count`. Logical block
`LBA` maps to:

- stripe: `LBA / (data_members * blocks_per_chunk)`
- data index and in-chunk block from the remainder
- physical member around the rotating parity position
- member LBA: `stripe * blocks_per_chunk + block_in_chunk`

## Write Path

1. Logical writes are copied into the per-stripe cache and merged by stripe key.
2. `flushStripe()` drains one generation while holding that stripe's flush lock.
3. Dirty blocks are grouped by parity row. The cost model compares:
   - RMW media reads: old parity rows plus old dirty blocks.
   - RCW reconstruction reads: unchanged data blocks needed to rebuild parity.
4. RMW computes `new_parity = old_parity XOR old_data XOR new_data`; RCW
   reconstructs parity from the complete new data image.
5. A journal record containing sequence number, geometry, strategy, CRC digest,
   and every old/new member image is encoded with CRC-protected frames and made
   durable before member writes.
6. Data and parity images are written in order with crash hooks at boundary and
   byte-partial points.
7. Only after all member images are durable does the journal checkpoint advance
   and reclaim the record.

Recovery scans valid journal frames, repairs/truncates a torn append tail,
redo-es pending records idempotently, and checkpoints the replayed sequence.

## Degraded Mode and Rebuild

- A member can be marked offline at any time.
- Reads to a surviving member use the direct block path.
- Reads to a missing data block are reconstructed as
  `missing = parity XOR all other data`.
- Reads when the parity member is missing XOR all data chunks.
- Degraded writes update surviving data/parity consistently; writes destined for
  a missing data member are included in the parity reconstruction and journal.
- `replaceMember()` installs a new device; `rebuildMember()` reconstructs every
  physical block using the rotating parity role for each stripe.

## Embedding

The core depends only on the C++17 standard library. Custom storage can be
integrated by implementing `raid5::BlockDevice` and `raid5::IJournal`; the
included `MemoryBlockDevice` and `MemoryJournal` are deterministic reference
implementations used by the crash tests.

```cpp
#include "raid5/raid5_array.hpp"

using namespace raid5;

RaidConfig config;
std::vector<std::shared_ptr<BlockDevice>> disks;
for (uint32_t i = 0; i < config.member_count(); ++i) {
    disks.push_back(std::make_shared<MemoryBlockDevice>(
        config.member_block_count(), config.block_size));
}

MemoryJournal journal;
CrashInjector crash;
Raid5Array array(config, disks, journal, &crash);

Bytes block(4096, 0xAB);
array.writeBlock(0, block);
Bytes read_back = array.readBlock(0);
```

## Verification Coverage

The test suite verifies:

- RMW/RCW threshold decisions and coalescing of multiple dirty blocks.
- Multi-block chunks with 512-byte blocks, including full-stripe RCW, partial
  RMW, degraded write, physical replacement-image comparison and post-rebuild I/O.
- Four writer threads repeatedly updating different blocks of one hot stripe.
- 70 enumerated crash cases across two RMW and two RCW targets, including
  pre-journal, partial journal, each member-write boundary, byte-partial member
  writes, checkpoint stages and checkpoint commit.
- 80 randomized multi-write sequences with 480 injected crashes and repeated
  array reopen/replay.
- Degraded writes over every possible failed member followed by byte-for-byte
  logical volume and replacement-disk physical image comparison.
- Crashes during degraded writes to the failed member, replay, replacement and
  full rebuild.
- CRC frame rejection of truncated journal tails.

Every crash case compares the complete logical volume against the expected
pre-write or journal-committed image, reopens the array a second time for
idempotent recovery, and checks RAID-5 parity XOR consistency.
