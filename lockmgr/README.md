# lockmgr

Strict 2PL deadlock-prevention lock manager for a Go database transaction
manager. Standard library only. Import path:

```go
import "prescreen.local/ps-e1140dc2c0/lockmgr"
```

## Protocols

- `lockmgr.WaitDie` — older transactions (smaller unique timestamp) wait on
  younger holders; younger requesters against older holders abort immediately
  (`AbortDie`) and retry with the same timestamp via `Txn.Restart`.
- `lockmgr.WoundWait` — older requesters preempt younger conflicting holders
  (`AbortWound`), stripping all of the victim's locks and queue entries and
  waking compatible waiters; younger requesters wait on older holders.

Timestamps are globally unique and monotonic (`Begin`); `Restart` keeps the
original timestamp, so the total order `Older < Younger` makes wait-for
cycles mathematically impossible without a global wait graph.

## Features

- Per-key request queues with `S`/`X` compatibility and FIFO pumping.
- Same-transaction reentrant locks and `S -> X` upgrade; upgrade requests are
  enqueued at the head so they precede later new `X` requests, and
  concurrent multi-transaction upgrades are resolved by the timestamp
  protocol (one winner, the other dies/is wounded and retries).
- Strict 2PL: no per-key unlock; all locks release together at
  `Commit`/`Abort` (or protocol abort cleanup). The pump wakes exactly one
  compatible consecutive run of `S` locks or a single `X` lock.
- `Manager.Snapshot()` and `Manager.DebugCheck()` for diagnostics and
  invariant verification; `Manager.Stats()` counters.

## Example

```go
mgr := lockmgr.NewManager(lockmgr.WaitDie) // or lockmgr.WoundWait
ctx := context.Background()
tx := mgr.Begin()
err := tx.Lock(ctx, "account:42", lockmgr.Exclusive)
if errors.Is(err, lockmgr.ErrAborted) {
    if rerr := tx.Restart(); rerr != nil {
        return rerr
    }
    // Re-run the transaction body with the original timestamp.
}
// ... protected read/write ...
return tx.Commit()
```

`Manager.Run(ctx, fn)` wraps the begin/retry/commit loop for retryable
transaction bodies.

## Tests

```bash
gofmt -l lockmgr/
go vet ./...
go test ./lockmgr/ -count=1
go test -race ./lockmgr/ -count=1
go test -race ./lockmgr/ -run 'TestStress' -count=1
```

The suite includes deterministic protocol/queue tests and multithreaded
high-contention randomized cross-access stress (including concurrent
`S -> X` upgrade storms) with a background invariant inspector, post-run
zero-residue snapshot checks, and a deadline watchdog that turns any
deadlock or lost wakeup into a failure.
