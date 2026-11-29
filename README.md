# Ray-style Distributed Object Ownership

`prescreen.local/ps-6a65956d3f` is a zero-dependency Go package that simulates
Ray's decentralized ownership model in one process. It models multiple nodes,
object replicas, owner-side reference counting, nested borrowing, lineage
retention, node failures, and minimal DAG reconstruction.

## Reference state machine

Each object has one owner and five independent reference classes:

| Ref | Meaning |
| --- | --- |
| `Local` | Processes on the owner node hold the object. |
| `Submitted` | An in-flight task has the object as an argument. |
| `Borrowed` | A remote node currently holds a borrowed ref. |
| `Nested` | A borrower embedded the ref in an object it owns. |
| `Lineage` | A dependent output retains the input's lineage for replay. |

The object is collected exactly when `Local + Submitted + Borrowed + Nested +
Lineage == 0`. Collection removes directory replicas, releases nested-out links,
and recursively releases lineage refs, so collecting a leaf output can cascade
through a whole inactive lineage chain.

## Borrowing protocol

```go
token, _ := e.Borrow("X", "node-b")       // Borrowed++
_ = e.ForwardBorrow(token, "node-c")      // transfer without changing count
token, _ = e.Borrow("X", "node-b")
_ = e.NestBorrow(token, "Y")              // Borrowed--, Nested++
_ = e.ReleaseCarrier("Y")                 // Nested--, possibly collect X
```

`NestBorrow` requires the carrier object to be owned by the borrower. The
borrower's `ContainedInOwned` chain is recorded, so multi-level nesting
`X -> Y -> Z` keeps `X` alive until `Z` releases `Y` and `Y` releases `X`.
`FailNode` releases local refs and borrowed refs held by the failed node;
forwarded borrows remain owned by the new borrower.

## Lineage and reconstruction

`SubmitTask` creates the output objects, takes `Submitted` refs on every input
occurrence, and registers a retained `TaskSpec` with one `Lineage` ref per
distinct input. `FinishTask` materializes outputs and releases `Submitted` refs.

Lineage is charged against a global byte budget:

```go
e := ownership.NewEngine(ownership.WithLineageBudget(1 << 20))
_ = e.PinLineage("hot-output") // essential entries are skipped by FIFO eviction
```

When the budget is exceeded, the oldest unpinned entry is evicted, its lineage
refs are released, and its outputs are marked `LineageTrimmed` and
non-recomputable. A later reconstruction attempt returns an `ObjectLostError`
with cause `lineage_trimmed`.

`FailNode` removes replicas from the dead node, marks owner-death objects
fatal, and (by default) plans recovery for objects whose owner is still alive:

```go
report, _ := e.FailNode("node-c")
plan := report.Plans["C"]
result, _ := e.ExecutePlan(plan, "node-d")
```

The planner walks lineage upward and skips intermediate objects that still have
a live replica. Tasks are executed in topological order. Each replay consumes
one `MaxRetries` slot; zero means no replay, and a negative value means
unlimited. Non-deterministic tasks, exhausted retries, missing lineage, and
owner death all produce `ObjectLostError`/`OwnerDiedError` values that are
propagated to waiting tasks.

## Failure semantics

- Losing a replica on one node does not lose an object while another replica
  survives.
- Losing all replicas of an object with a live owner marks it lost and enables
  lineage planning.
- Losing the owner of an object makes all replicas unusable and immediately
  fails pending downstream tasks with `OwnerDiedError`; the error propagates
  through outputs to further dependents.
- Memory-overflow replicas are marked `Spilled` and do not consume resident
  node memory. `SpillObject` frees resident memory explicitly.

## Tests

The multi-node simulation suite covers:

- exact five-class refcount transitions and zero-ref GC;
- multi-level nested borrowing that must not collect early;
- directory capacity overflow, spill marking, and replica cleanup;
- FIFO lineage budget eviction with pinned entries and cascade collection;
- recovery that skips live intermediate objects and replays only the minimal
  missing task subgraph in topological order;
- retry exhaustion, non-deterministic replay rejection, and waiting-task error
  propagation;
- object-owner and task-owner death propagation.

Run:

```sh
go test -race ./...
```
