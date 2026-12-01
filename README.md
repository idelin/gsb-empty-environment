# Raft C++17 State-Machine Library

Zero-dependency Raft core for high-availability coordination services. The
library performs no I/O of its own. Every operation returns a `StepResult`
containing:

- outbound Raft messages to transport,
- persistence operations to apply in order,
- newly committed entries to hand to the application,
- completed linearizable-read results.

The host application owns networking, durable storage, timers, and the
application state machine.

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The library and tests are compiled with:

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## Public API

The public header is `include/raft/raft.hpp`.

When installed, the CMake package is importable as:

```cmake
find_package(raft CONFIG REQUIRED)
target_link_libraries(your_target PRIVATE raft::raft)
```

A `RaftNode` is a single-threaded state machine; serialize `Tick`, `Receive`,
and client API calls through the owning actor/event loop.

```cpp
raft::Membership initial =
    raft::Membership::simple(raft::Config{{1, 2, 3}});
raft::Options options;
options.election_timeout_min = 30;
options.election_timeout_max = 60;
options.heartbeat_interval = 10;
options.random_seed = 42;

raft::RaftNode node(/*id=*/1, initial, options);

raft::StepResult result = node.Tick();
result = node.Receive(std::move(message));
```

`Propose` and `ProposeConfigChange` return a `ProposalResult`; accepted
proposals expose their initial messages and persistence work in
`proposal.step`.

```cpp
raft::ProposalResult proposal =
    node.Propose(/*command bytes=*/{1, 2, 3});

raft::ProposalResult config =
    node.ProposeConfigChange(raft::Config{{1, 2, 3, 4}});
```

An application should normally:

1. Feed each returned `Message` to the transport.
2. Apply every `PersistOp` in order to stable storage.
3. Apply entries from `StepResult::applied` to its state machine.
4. Call `AdvanceApply(index)` after those entries are durable/applied; this
   advances `last_applied` and can complete pending reads.
5. Return completed `ReadResult` values to readers.

`Read(id)` captures the current commit index, obtains leadership confirmation
from a majority (both majorities in the joint configuration), and completes
only after `last_applied >= captured commit index`. Read IDs must be unique
while a read is pending.

`CreateSnapshot(data)` creates a snapshot at `last_applied` and returns
persistence plus log-compaction work. The snapshot membership is captured
alongside the application data so restart is self-contained.

## Persistence Contract

`PersistentState` contains `HardState`, `Snapshot`, and contiguous log
entries. The incremental `PersistKind` operations have these meanings:

| Operation | Durable effect |
| --- | --- |
| `HardState` | Replace persisted term, vote, and commit index |
| `AppendLog` | Append the supplied entries |
| `TruncateLog` | Remove entries with index `>= index` |
| `SaveSnapshot` | Replace the persisted snapshot |
| `ResetLog` | Remove entries with index `<= index` |

Apply operations in the order emitted. A restart passes the resulting
`PersistentState` back to the `RaftNode` constructor, which validates and
restores the contiguous log suffix.

## Implemented Protocol Features

- Pre-Vote campaigns that never mutate a partitioned node's term.
- Randomized election timeout derived deterministically from the node ID and
  `random_seed`.
- Leader election using term-specific votes and up-to-date log checks.
- AppendEntries replication with truncation only at the first conflicting
  suffix entry.
- Fast rollback using `ConflictTerm` / `ConflictIndex`.
- Current-term commit rule plus a leader no-op when an inherited uncommitted
  suffix must be made committable (Figure 8 safety).
- Chunked InstallSnapshot with resumable offsets, duplicate/overlap handling,
  final log reset, and snapshot membership restoration.
- ReadIndex leadership confirmation and apply-index gating.

## Joint Consensus

`ProposeConfigChange(C_new)` starts a transition by appending
`C_old,new`. The leader automatically appends `C_new` after `C_old,new`
commits. A second configuration proposal is rejected while one is pending or
while the committed configuration is joint.

During the joint phase:

- elections require a majority of both voter sets,
- commit calculation takes the lower progress threshold from both sets,
- reads require confirmation from both sets.

If the leader is absent from `C_new`, it sends `TimeoutNow` to the best
replicated member of `C_new`, steps down after the `C_new` entry commits, and
the new configuration elects a new leader without losing committed state.

## Tests

`tests/raft_tests.cpp` contains a deterministic discrete-event simulator
covering:

- election and replicated command application,
- single-voter cluster operation,
- ReadIndex partition and delayed-apply behavior,
- Pre-Vote term stability under long isolation,
- divergent-log fast rollback and conflict-hint generation,
- streamed snapshot installation, suffix truncation, and stale-snapshot
  rejection,
- joint quorum enforcement for commit and election,
- one-in-flight configuration changes and automatic `C_new` completion,
- removal of the sitting leader and uninterrupted subsequent writes,
- network loss, duplication, reordering, partitions, crashes, and restarts,
- deterministic replay of an identical seeded history,
- continuous checks for Election Safety, Log Matching, and State
  Machine Safety.
