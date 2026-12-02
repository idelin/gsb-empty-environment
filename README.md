# Multi-Level Hierarchical Timing Wheel

A header-only, zero-dependency C++17 timing wheel for high-throughput event
runtimes and connection managers. It supports millions of pending timers, stable
handles, O(1) cancellation and in-place rescheduling, exact cascades across
multiple wheel levels, and large forward clock jumps.

## Files

- `include/gsb/timing_wheel.hpp`: library implementation.
- `include/timing_wheel.hpp`: convenience umbrella header and namespace alias.
- `tests/differential_test.cpp`: deterministic tests, randomized differential
  tests against an ordered `std::map` reference, and the million-timer stress
  mode.
- `tests/signed_differential_test.cpp`: randomized differential coverage for
  `std::int64_t` ticks.
- `CMakeLists.txt`: header-only interface target and CTest targets.

## Build and Verification

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j
ctest --test-dir build --output-on-failure

# Million-timer stress test:
./build/timing_wheel_stress --stress

# Repeat the randomized differential suite with another seed base:
TW_SEED_BASE=12345 ./build/timing_wheel_differential
```

The default CTest suite runs the unsigned 64-bit differential tests, the signed
`int64_t` differential tests, and the million-timer stress test. The
differential generator covers insertions, cancellations, reschedules, zero and
one-tick advances, level-boundary delays, and large clock jumps.

## Usage

```cpp
#include "gsb/timing_wheel.hpp"

using namespace gsb::timing_wheel;

TimingWheel<std::uint64_t> wheel(/*slot_count=*/256, /*level_count=*/8);

TimerHandle handle = wheel.schedule_after(
    1000, [](TimerHandle self) {
        // Fired exactly once at tick 1000.
        (void)self;
    });

wheel.advance_by(1);       // Advance one tick.
wheel.advance_to(1'000);   // Or jump directly to an absolute tick.

wheel.cancel(handle);                 // O(1), generation-checked cancellation.
wheel.reschedule_after(handle, 500); // Stable handle remains unchanged.
```

Callbacks may accept either `TimerHandle` or no arguments:

```cpp
wheel.schedule_after(10, [] { /* no handle */ });
wheel.schedule_after(10, [](TimerHandle handle) { /* handle */ });
```

The template parameter is the integral tick type. One tick can represent one
nanosecond, millisecond, or any other application-defined resolution:

```cpp
using Ticks = std::int64_t;
TimingWheel<Ticks> wheel(256, 8);

auto delay_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::milliseconds(250))
                    .count();
wheel.schedule_after(delay_ns, callback);
wheel.advance_by(delay_ns);
```

With `slot_count = 256` and `level_count = 8`, level `l` spans `256^l` ticks and
the complete hierarchy covers `256^8 = 2^64` ticks. If a delay exceeds the
configured hierarchy, the wheel automatically appends another level.

## Ordering and Cascade Semantics

- Each timer has a monotonic insertion/rescheduling sequence number.
- Every slot is an intrusive doubly linked list kept in sequence order.
- A level-`l` slot represents a block of `slot_count^l` ticks.
- When a block start is reached, its list is cascaded to level `l - 1` and
  merged by sequence number with any directly inserted lower-level timers.
- The leaf level contains one exact tick per slot. Leaf lists are therefore
  ordered by `(deadline, insertion sequence)`.
- Advancement jumps between occupied bucket starts using an occupancy bitmask;
  it never loops over every skipped tick during a large jump.
- Canceled nodes are unlinked in O(1); handle generations prevent stale handles
  from touching reused pool entries.
- Timer callbacks run synchronously from `advance_to`/`advance_by`. Callbacks may
  schedule, cancel, and reschedule timers, including the currently executing
  handle. The wheel is intended for a single driven event-loop thread; external
  synchronization is required if multiple threads access it.

## Complexity

- `schedule_after` / `schedule_at`: O(1) wheel insertion.
- `cancel`: O(1) stable-handle removal.
- `reschedule_after` / `reschedule_at`: O(1) remove-and-reinsert.
- Cascade work is amortized over the fixed hierarchy depth: each timer moves
  down at most one level per cascade and each merged list is scanned a constant
  number of times per level.
- Memory usage is O(active timers + `slot_count * level_count`) plus the timer
  pool and reusable free list.
