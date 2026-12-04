# snapshotter

This package is a standard-library-only, metadata-oriented Snapshotter state
machine with OverlayFS mount parameter generation and lease-aware garbage
collection.

```go
s := snapshotter.NewSnapshotter(rootDir)

_ = s.Prepare("base-build", "")     // writable root Active snapshot
_ = s.Commit("base", "base-build")  // immutable Committed layer
_ = s.Prepare("container", "base")
mounts, _ := s.Mounts("container")
```

## Invariants

- `Prepare` and `View` require a `Committed` parent, or an empty parent for a
  root snapshot. Active and View parents are rejected.
- `Commit` only accepts an Active snapshot and atomically replaces its
  temporary key with `name`. Views and duplicate names are rejected.
- `Remove` only accepts leaves. `ErrHasChildren` is returned otherwise.
- A snapshot keeps an internal stable ID, so committing a parent never
  invalidates descendant parent links.
- Every state transition and GC pass runs under the same mutex. Concurrent
  Commit/Remove races therefore have one winner and deterministic errors for
  the losers.

## Mounts

`Mounts(key)` returns `LowerDirs` ordered from the nearest parent to the oldest
ancestor, plus `UpperDir`, `WorkDir`, `ReadOnly`, and OverlayFS options.

- Active with a parent: OverlayFS with `lowerdir=...`, `upperdir=...`,
  `workdir=...`.
- View with one lower layer: direct `bind` + `ro` of that base layer.
- View with multiple lower layers: OverlayFS `lowerdir=...` + `ro`.
- Committed layers: the same single-layer bind/multi-layer overlay distinction,
  including the committed layer itself in its read-only lower stack.

## Leases And GC

- `CreateLease`, `AssociateLease` / `Prepare(..., WithLease(id))`,
  `DeleteLease`, and `ExpireLeases` manage protection roots.
- A snapshot associated with an active lease and its complete ancestor chain
  are protected.
- A `gc.ref` label on a lease or snapshot explicitly pins the named snapshot
  chain. Values may contain comma- or space-separated snapshot keys or names.
- `GC` expires due leases, computes reachability, and deletes unreachable
  snapshots children-first in reverse topological order.
- `GCResult.Usage` reports on-disk bytes per layer. A layer reached by exactly
  one live root is `Exclusive`; one reached by multiple roots is `Shared`.
