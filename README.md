# htb.hpp — embeddable C++17 Hierarchical Token Bucket scheduler

A single-header, zero-external-dependency implementation of the Linux
`tc`/`sch_htb` Hierarchical Token Bucket traffic shaper, designed for the
forwarding data plane of a multi-tenant gateway.

Everything lives in `include/htb/htb.hpp` under the `htb` namespace. The
only requirements are a C++17 compiler and the standard library.

## Model

Each class owns two byte token buckets driven by a caller-supplied monotonic
virtual nanosecond clock:

- `tokens` — guaranteed bucket, refilled at `rate`, capped at `burst`.
- `ctokens` — upper-limit bucket, refilled at `ceil`, capped at `cburst`.

Both buckets may go negative when an over-sized packet is sent; the debt is
repaid exactly as the clock advances. Sub-byte refill fractions are kept in a
128-bit accumulator, so even extremely fine clock steps never lose bandwidth
and the long-run rate is exact.

Three-state colour machine:

| Colour | Condition | Meaning |
| --- | --- | --- |
| `CAN_SEND` (green) | `tokens >= 0` | dequeued directly at its own priority |
| `MAY_BORROW` (yellow) | `tokens < 0 && ctokens >= 0` | must borrow from the nearest green ancestor |
| `CANT_SEND` (red) | `ctokens < 0` | parked until a bucket refill |

A yellow leaf walks the parent chain and registers as an active borrower in
the scheduling row of the nearest `CAN_SEND` ancestor. A red ancestor, or an
all-yellow chain with no green ancestor, blocks the leaf. When nothing can be
sent, `next_wakeup_ns` returns the exact earliest virtual timestamp at which
the head packet becomes sendable (rounded up, never an early spurious wake).

Scheduling rows are keyed by `(tree level, prio)` and scanned from the lowest
level and highest priority first. Within one row, ready leaves share bandwidth
with canonical Deficit Round Robin using each class's `quantum`; a head packet
larger than the quantum accumulates quantum across inner rounds and can never
starve. On every successful leaf transmission, both buckets of the leaf and of
every ancestor up to the root are atomically charged.

## Building and testing

The required warning profile is enforced in the CMake target:

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

Or compile directly:

```sh
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude tests/test_htb.cpp -o htb_tests
./htb_tests
```

`unsigned __int128` is used for overflow-safe intermediate arithmetic; it is a
first-class extension on GCC and Clang and compiles cleanly under the required
flags above.

## Minimal example

```cpp
#include "htb/htb.hpp"

htb::Scheduler sched;
sched.add_root(1, htb::ClassConfig{/*rate*/4000, /*ceil*/4000,
                                   /*burst*/4000, /*cburst*/4000,
                                   /*quantum*/1000, /*prio*/0});
sched.add_class(2, 1, htb::ClassConfig{1500, 4000, 1500, 4000, 1000, 0});
sched.add_class(3, 1, htb::ClassConfig{500, 4000, 500, 4000, 1000, 7});

sched.enqueue(2, htb::Packet{100, /*cookie*/0}, now_ns);

if (auto packet = sched.dequeue(now_ns)) {
    // send packet->size bytes, carry packet->cookie
} else if (auto wake = sched.next_wakeup_ns(now_ns)) {
    // arm the timer for *wake nanoseconds
}
```

## Public API summary

- `add_root(id, config)` / `add_class(id, parent_id, config)` — build an
  arbitrary-depth tree; validates `rate <= ceil`, `burst <= cburst`,
  `prio in [0,7]`, `child.ceil <= parent.ceil` and that the sum of child
  guaranteed rates never exceeds the parent `ceil`.
- `enqueue(leaf_id, packet, now_ns)` — append to a leaf FIFO.
- `dequeue(now_ns)` — send one packet if any leaf is currently eligible,
  charging the full leaf-to-root path; otherwise returns `std::nullopt`.
- `next_wakeup_ns(now_ns)` — exact earliest sendable timestamp, or
  `std::nullopt` when no packet is queued.
- `update_config(id, config)` / `set_prio(id, prio)` — online reconfiguration
  that preserves every queued packet, token debt and queue order.
- `color`, `tokens`, `ctokens`, `queue_depth`, `stats`, `has_pending` —
  observability helpers.

## Acceptance coverage

`tests/test_htb.cpp` contains 15 scenarios / 91 assertions covering guaranteed
rate isolation, idle-sibling borrowing up to `ceil`, green-over-yellow and
priority ordering, DRR quantum weighted sharing (measured ~2.99:1 for a
300:100 quantum ratio), leaf-to-root hierarchical charging, large-packet
negative-debt repayment with exact wake-up, deep trees, FIFO ordering, online
reconfiguration without packet loss, input validation and clock monotonicity.
