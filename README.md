# pcache — deterministic Linux page-cache writeback simulator

A zero-dependency, embeddable C++17 library that simulates the Linux
page-cache dirty-throttling and BDI (Backing Device Info) writeback engine.
Everything runs on a single thread against a deterministic **virtual clock**,
so identical inputs always produce bit-for-bit identical output — there is no
real-time, threading, or platform dependency.

The code reproduces the four classic mechanisms of `mm/page-writeback.c` and
`fs/fs-writeback.c`.

## What it models

### 1. Dual thresholds and smooth setpoint control

Each engine is configured with `background_thresh` and `dirty_thresh`.

- Below `freerun = (background_thresh + dirty_thresh) / 2`, writers are never
  throttled.
- Between `freerun` and `dirty_thresh`, a cubic position factor
  (`position_factor`, a smoothstep Hermite cubic with the same S-shape as the
  kernel's `pos_ratio` interpolation) scales each writer's allowed dirty rate
  from full bandwidth down toward zero.
- The sleep returned to a writer grows smoothly as pages approach
  `dirty_thresh`, but is always clamped by `max_pause_us`, so a process is
  slowed rather than hard-locked. Under continuous over-subscription the global
  unstable count converges to an interior setpoint instead of running away.

### 2. Strict per-BDI proportional isolation

Every backing device tracks its completed writeback throughput with an EWMA
(`bdi_write_bandwidth` analogue). Its share of the global budget is

```
bdi_thresh     = dirty_thresh      * bdi_bw / sum(all bdi_bw)
bdi_background = background_thresh * bdi_bw / sum(all bdi_bw)
```

Each BDI runs its own `freerun..bdi_thresh` controller. A saturated slow disk
that exceeds its private limit is throttled on its own, while a fast disk that
stays under its own limit keeps writing unthrottled. The effective pause for a
writer is the stronger of the global and the per-BDI recommendation.

### 3. Expiry-based anti-starvation periodic writeback

Each inode records an oldest-outstanding `dirtied_when`. On every flusher tick
the scheduler:

1. services high-priority `fsync` work first (FIFO across callers);
2. then drains **expired** inodes (`now - dirtied_when >=
   dirty_expire_us`), ordered oldest-first and served with a fair per-inode
   page quota so one hot inode cannot monopolize the device;
3. finally uses any remaining per-tick bandwidth budget on fresh inodes.

### 4. fsync barrier and writeback redirty

Pages move through `CLEAN -> DIRTY -> WRITEBACK -> CLEAN`. A write that lands
while a page is under I/O transitions `WRITEBACK -> WRITEBACK_REDIRTY` and
bumps the page version; the in-flight I/O is allowed to finish, then the
scheduler re-issues the newest version. `fsync(inode)` enqueues a priority
barrier and advances the virtual clock until every page of the inode is clean
with its newest version durable (`persisted_version == version`), so no
concurrent overwrite is ever lost.

## Layout

```
include/pcache/writeback.hpp   public, self-contained API and data model
src/writeback.cpp              engine implementation
tests/test_writeback.cpp       deterministic virtual-clock test suite
CMakeLists.txt / Makefile      zero-dependency build + ctest target
```

The public header includes only the C++ standard library; there are no
external or OS-specific dependencies.

## Minimal usage

```cpp
#include "pcache/writeback.hpp"
using namespace pcache;

VirtualClock clock;
EngineConfig cfg;
cfg.background_thresh = 8 * 1024 * 1024;   // 8 MiB
cfg.dirty_thresh      = 16 * 1024 * 1024;  // 16 MiB
cfg.dirty_expire_us   = 10'000;            // 10 ms

WritebackEngine engine(cfg, clock);
auto hdd  = engine.add_bdi({"hdd",  10 * 1024 * 1024, 10 * 1024 * 1024});
auto nvme = engine.add_bdi({"nvme", 400 * 1024 * 1024, 400 * 1024 * 1024});
auto ino  = engine.add_inode(nvme, 100);
auto writer = engine.add_writer(nvme, kPageSize);

// Dirty a page and ask how long (virtual us) the writer should sleep.
tick_us_t pause = engine.dirty_and_balance(writer, ino, /*page*/ 1, kPageSize);

clock.advance(1'000);   // one flusher period
engine.tick();          // complete I/O, run expiry/fair/fsync scheduling

engine.fsync(nvme, ino);  // priority barrier drain
```

Key introspection helpers: `stats()`, `bdi_bandwidth_bps`, `bdi_thresh`,
`bdi_dirty_bytes`, `freerun`, `find_page` (state + versions), and
`find_writer` (throttle counters and last reason).

## Building and testing

The library and tests compile cleanly with the required strict flag set:

```
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

Make:

```
make test
```

CMake / CTest (out of tree):

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

## Test coverage

The deterministic suite (`tests/test_writeback.cpp`, 226 assertions) verifies:

- **State machine** — all four states and the legal transitions, including
  `WRITEBACK -> WRITEBACK_REDIRTY` and re-issue to `CLEAN`.
- **EWMA bandwidth** — the estimate converges to within +/-25% of sustained
  device throughput and drives a proportional `bdi_thresh`.
- **Strict BDI isolation** — four over-subscribing HDD writers hit their
  per-BDI limit while an independent NVMe writer is never paused and stays
  within its own proportional threshold.
- **Global setpoint convergence** — under sustained load the global unstable
  count is pinned at the `freerun` setpoint, never runs past `dirty_thresh`
  (no OOM), and writes keep progressing (no hard lock-up).
- **Expiry anti-starvation** — a cold inode is flushed within
  `dirty_expire_us` plus a small scheduler slack even while a hot inode is
  flooded continuously.
- **Redirty / fsync integrity** — repeated in-flight overwrites all survive:
  after `fsync`, `persisted_version == version` for every page.
- **Determinism** — two identical runs yield identical engine snapshots.

The same suite also runs clean under AddressSanitizer and UndefinedBehavior
Sanitizer (`-fsanitize=address,undefined`).
