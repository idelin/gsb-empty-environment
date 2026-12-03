# Zab Synchronization and Broadcast Package

`prescreen.local/ps-e5ab9148e8/zab` is a standard-library-only Go package for
ZooKeeper-style Zab recovery adjudication and ordered transaction broadcast.

## Core Types

- `ZXID`: `uint64` with high 32-bit epoch and low 32-bit counter.
- `Entry`: one `ZXID` plus opaque transaction payload.
- `Log`: ordered indexed log with committed prefix, conflict detection,
  truncation guard, snapshot replacement, and fingerprints.
- `Discovery` / `DiscoverNewEpoch`: quorum collection for `CEPOCH` and
  `ACKEPOCH`, producing `NewZXID(maxOldEpoch+1, 0)`.
- `SyncPlanner` / `SyncPlan`: exact ordered `DIFF`, `TRUNC`, and `SNAP`
  instructions for each follower.
- `LeaderBroadcast` / `FollowerBroadcast`: `PROPOSAL -> quorum ACK -> COMMIT`
  state machines with epoch rejection.

## Example

```go
package main

import (
    "log"

    "prescreen.local/ps-e5ab9148e8/zab"
)

func main() {
    discovery, err := zab.DiscoverNewEpoch(3,
        zab.EpochMessage{Type: zab.CEPOCH, Observation: zab.EpochObservation{NodeID: "leader", Epoch: 1}},
        zab.EpochMessage{Type: zab.ACKEPOCH, Observation: zab.EpochObservation{NodeID: "f1", Epoch: 1}},
        zab.EpochMessage{Type: zab.ACKEPOCH, Observation: zab.EpochObservation{NodeID: "f2", Epoch: 1}},
    )
    if err != nil {
        log.Fatal(err)
    }

    leaderLog := zab.NewLog()
    previous := zab.Entry{ZXID: zab.NewZXID(1, 1), Payload: []byte("previously-committed")}
    if err := leaderLog.Append(previous); err != nil {
        log.Fatal(err)
    }
    if err := leaderLog.CommitThrough(previous.ZXID); err != nil {
        log.Fatal(err)
    }
    leader, err := zab.NewLeaderBroadcast("leader", 3, discovery.NewEpochNumber, leaderLog)
    if err != nil {
        log.Fatal(err)
    }

    followerLog := zab.NewLog()
    follower, err := zab.NewFollowerBroadcast("f1", discovery.NewEpochNumber, followerLog)
    if err != nil {
        log.Fatal(err)
    }

    planner, err := zab.NewLogSyncPlanner(leaderLog)
    if err != nil {
        log.Fatal(err)
    }
    plan, err := planner.WithNewEpoch(discovery.NewEpoch).Plan(zab.PeerStateFromLog("f1", followerLog))
    if err != nil {
        log.Fatal(err)
    }
    if err := plan.Apply(followerLog); err != nil {
        log.Fatal(err)
    }

    proposal, _, err := leader.Propose([]byte("metadata:/key=value"))
    if err != nil {
        log.Fatal(err)
    }
    ack, err := follower.HandleProposal(proposal)
    if err != nil {
        log.Fatal(err)
    }
    commits, err := leader.HandleAck(ack)
    if err != nil {
        log.Fatal(err)
    }
    for _, commit := range commits {
        if err := follower.HandleCommit(commit); err != nil {
            log.Fatal(err)
        }
    }
}
```

For a three-node cluster, the leader's local acknowledgement plus one follower
ACK reaches the strict-majority quorum of two. For larger clusters, deliver
ACKs from the required number of distinct followers.

## Safety Rules

- The same `ZXID` with different payloads returns `ErrConflictZXID`.
- `Log.Truncate` refuses a boundary below `CommittedThrough` with
  `ErrTruncateCommitted`.
- A follower whose committed history conflicts with or exceeds the leader's
  committed history causes `ErrCommittedDivergence`.
- Followers reject proposals and commits whose epoch differs from the current
  epoch with `ErrStaleEpoch`.
- A peer `LastZXID` below `minCommittedLog` receives `SNAP`; an extra
  uncommitted suffix above the common prefix receives `TRUNC`; missing
  committed entries receive `DIFF`, optionally after `TRUNC`.

## Tests

```bash
gofmt -l zab
go test ./... -count=1
go vet ./...
go test -race ./zab -count=1
```

The end-to-end test `TestMultiRoundLeaderSwitchForkTruncationAndSnapshot`
drives four epochs, repeated leader changes, cross-epoch stale tails, fork
truncation, a snapshot-only new node, and final fingerprint equality across all
five replicas.
