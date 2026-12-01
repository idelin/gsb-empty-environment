# partition

Zero-external-dependency Go package for a distributed message-queue partition
replica.

## Contents

- `Log`: segmented, dense, append-only log with segment rotation and truncation.
- `LeaderEpochCache`: monotonic `(leaderEpoch, startOffset)` mappings and epoch
  end-offset lookup.
- `Replica`: per-replica log, epoch cache, local HW and Fetch application.
- `Partition`: leader election, ISR membership, min.insync.replicas protection,
  HW advancement, `OffsetsForLeaderEpoch`, reconciliation and committed reads.

## Core invariant

`HighWatermark` is an exclusive committed frontier: records with
`Offset < HighWatermark` are visible to consumers. The leader advances HW only
to the minimum confirmed LEO across the current ISR, and only after at least
one record in the current leader epoch has been confirmed by every ISR member.

After a leader change or restart, a follower calls `ReconcileFollower`, which
sends an `OffsetsForLeaderEpoch` query to the current leader and truncates its
divergent tail at the negotiated epoch boundary before Fetching new records.
Truncation is rejected if it would move below the follower's committed HW.

## Deterministic test

```sh
go test ./... -count=1
go test -race ./partition
```

The main simulation in `consistency_test.go` exercises three leader changes
across epochs 0–3, three replicas, timeout removal/rejoin,
`min.insync.replicas` rejection, crash/restart reconciliation, divergent tail
truncation, zero committed loss and dense monotonic consumer reads.

## Minimal flow

```go
cfg := partition.DefaultConfig()
cfg.MinInSyncReplicas = 2
p, _ := partition.NewPartition("orders-0", cfg, "broker-1", "broker-2", "broker-3")
now := time.UnixMilli(1_700_000_000_000)
_ = p.Bootstrap("broker-1", now)

_, _ = p.ReconcileFollower("broker-2", now)
_, _ = p.ReconcileFollower("broker-3", now)

result, _ := p.Produce(now, []byte("key"), []byte("value"))
_, _ = p.PullAndApply("broker-2", now, 64)
_, _ = p.PullAndApply("broker-3", now, 64)

records, _ := p.ReadCommitted(0, 64)
_ = result
_ = records
```

In a real broker, `PullAndApply` is the in-process equivalent of a follower
Fetch loop; the protocol methods `Fetch`, `AcknowledgeLEO` and
`OffsetsForLeaderEpoch` remain available for network adapters.
