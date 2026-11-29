# CAKE-style Queue Management Core (`cake`)

A zero-dependency, header-only C++17 implementation of the four coupled
algorithms at the heart of the Linux CAKE qdisc:

1. **COBALT** — a CoDel + BLUE hybrid active queue manager.
2. **Sparse-flow-boost DRR++** — `NEW_FLOWS` / `OLD_FLOWS` deficit round-robin.
3. **8-way set-associative flow hash** — 1024 slots in 128 sets of 8 ways.
4. **Diffserv4 tins** — Bulk / BestEffort / Video / Voice quotas with
   priority, capacity borrowing and anti-starvation refill.

Everything lives under `include/cake/` and uses only the C++17 standard
library. There is no heap requirement in the data path beyond the per-flow
packet deques.

## Layout

| Header | Responsibility |
| --- | --- |
| `include/cake/types.hpp` | `Time` (ns), `Packet`, `Tin`, DSCP→tin mapping, splitmix hash, deterministic xorshift PRNG |
| `include/cake/cobalt.hpp` | CoDel sojourn state machine, ECN marking/fallback, BLUE `p_drop` |
| `include/cake/flow_scheduler.hpp` | 8-way flow table + `NEW_FLOWS`/`OLD_FLOWS` DRR++ |
| `include/cake/cake.hpp` | Four-tin `CakeQdisc` with per-window byte quotas |
| `tests/cake_tests.cpp` | Deterministic simulation tests (56 checks) |

## Building and testing

The required strict flag set is enforced in both build systems:

```sh
make test
# or
cmake -S . -B build/cmake
cmake --build build/cmake
ctest --test-dir build/cmake --output-on-failure
```

Both compile with `-std=c++17 -Wall -Wextra -Wconversion -Werror` and the
library additionally builds cleanly under
`-Wpedantic -Wshadow -Wsign-conversion -Wold-style-cast`.

## Minimal usage

```cpp
#include "cake/cake.hpp"

cake::CakeQdisc qdisc;                 // default Diffserv4 weights

cake::Packet p;
p.flow_id = 1234;
p.length  = 1500;
p.enqueue_time = now_ns;
p.dscp = 46;                           // EF -> Voice tin
p.ecn_capable = true;
qdisc.enqueue(p);

cake::Packet out;
if (qdisc.dequeue(now_ns, out)) {
    // out.ce_marked is set when COBALT marks instead of drops.
}
```

## Algorithm notes

### COBALT (`cobalt.hpp`)

- CoDel arms `first_above_time = now + interval` while head-packet sojourn is
  at least `target`; crossing that timestamp enters the dropping state.
- The inter-drop schedule follows the control law
  `drop_next = now + interval / sqrt(count)`; overdue work is caught up in a
  loop so the count rises under severe congestion.
- ECN-capable packets are CE marked instead of dropped. A configurable number
  of consecutive ineffective marks (`ecn_fallback_threshold`) latches ECN off,
  after which the flow is force-dropped so an unresponsive ECN flood cannot
  accumulate behind marks forever.
- Leaving the dropping state decrements `count` smoothly rather than
  resetting it, preserving ramp-up history.
- BLUE keeps a Q16 `p_drop` (`kBlueFloor`..`kBlueCeil == 1.0`). Every hard
  tail drop adds `kBlueStep`, enqueue applies the probability before the hard
  cap, and an idle tin decays it by `kBlueDecay`.

### DRR++ and the flow table (`flow_scheduler.hpp`)

- A flow id is splitmix-hashed to one of 128 sets and placed in a free way;
  full sets evict the shortest-queue flow, ties broken by oldest insertion.
- New and idle-recovering flows enter `NEW_FLOWS`, receive one quantum and
  are served ahead of `OLD_FLOWS`. Exhausting the quantum while backlogged
  demotes them; `OLD_FLOWS` use standard DRR credit rotation.

### Diffserv4 tins (`cake.hpp`)

- Tins are visited Voice → Video → BestEffort → Bulk while they hold backlog
  and quota, so high-priority traffic leads and may borrow idle capacity.
- When every backlogged tin is capped, all quotas refill together. A tin that
  exceeded its weight is therefore rotated back into the shared pool, keeping
  Bulk traffic starvation-free.

## Determinism

All tests use fixed PRNG seeds and a manually advanced nanosecond clock; no
wall-clock time or global randomness is used, so runs are bit-for-bit
reproducible.
