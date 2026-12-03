# EPaxos deterministic consensus package

`prescreen.local/ps-df01babca9/epaxos` is a standard-library-only Go package
for a multi-active storage control plane. It implements the adjudication core
of Egalitarian Paxos and the deterministic Tarjan-SCC execution order.

## Import

```go
import epaxos "prescreen.local/ps-df01babca9/epaxos"
```

The package does not depend on a network stack. `Node` exposes synchronous
message handlers for an embedder's transport; `Cluster` is an in-process
reference wiring and test harness.

## Quorum rules

The Fast-Path formula from the task is evaluated literally by
`FastQuorum(F) = F + floor((F+1)/2)`. For cluster sizing the package uses
`F = floor(N/2)` in `FastQuorumSize(N)`:

| N | F = floor(N/2) | Fast quorum | Slow/Prepare quorum `floor(N/2)+1` |
|---:|---:|---:|---:|
| 3 | 1 | 2 | 2 |
| 5 | 2 | 3 | 3 |
| 4 | 2 | 3 | 3 |
| 6 | 3 | 5 | 4 |

`FastQuorumSet(nodes, leader)` returns a deterministic Fast-Path set that
always contains the command leader.

## Conflict detection

Commands carry exact `Key` coordinates:

```go
type Key struct {
    Namespace string
    Name      string
}

command := epaxos.NewKVCommand("cmd-1", epaxos.KeyValue{
    Key:   epaxos.Key{Namespace: "orders", Name: "42"},
    Value: "paid",
})
```

`ConflictDetector` is the strict interface boundary. `KeySetConflictDetector`
conflicts only when both `Namespace` and `Name` match. `ConflictFunc` adapts
range or domain-specific policies while remaining deterministic.

## Fast and slow commit

`Node.HandlePreAccept` merges the leader's `(Seq, Deps)` with every locally
known conflicting instance, including non-committed PreAccepted records.

`CheckFastPath(quorum, votes)` accepts only when all selected quorum replies
are valid and have exactly equal normalized `Attributes`. If equality fails,
`Cluster.Submit` unions every reply dependency set and takes the maximum seq,
then runs standard `Accept` at a non-zero `Ballot` and a majority quorum.

Ballots are ordered by `(Term, Leader)`. A Prepare or Accept carrying an older
ballot is rejected after a higher ballot promise; a newer Prepare returns the
local record without changing its phase.

## Explicit Prepare recovery

`AdjudicateRecovery(required, replies)` applies the takeover precedence:

1. Any `Committed` record wins. A Fast-Path committed tuple is selected
   exactly and only replayed through `Commit`; it never enters a new Accept
   or merge.
2. Otherwise the `Accepted` record with the highest ballot is adopted and
   re-proposed with the recovery ballot.
3. Otherwise all `PreAccepted` tuples are merged with `MergeAttributes`
   (`Seq=max`, `Deps=union`) and sent through Slow Path.
4. If no record exists, the instance is empty.

`Cluster.RecoverInstanceWithBallot` performs the fan-out, adjudication, and
continuation.

## Deterministic execution

`PlanCommitted` builds the dependency graph with edges
`command -> dependency`, runs `TarjanSCC`, orders the SCC condensation so
dependencies execute first, and sorts commands inside each SCC by
`(Seq, InstanceID)` ascending. The resulting `ExecutionPlan.Order` is the
unique total order for a fixed committed record set.

`Executor` applies the plan to a `StateMachine`, suppresses repeated
`Command.ID` deliveries, and records application order. `KVStore` is a
deterministic reference state machine.

## Quick start

```go
ids := []epaxos.NodeID{"dc-a", "dc-b", "dc-c", "dc-d", "dc-e"}
cluster := epaxos.NewCluster(ids, epaxos.KeySetConflictDetector{})
stores := cluster.AttachKV()

command := epaxos.NewKVCommand("write-1", epaxos.KeyValue{
    Key:   epaxos.Key{Namespace: "control", Name: "leader"},
    Value: "ok",
})

outcome, err := cluster.Submit("dc-a", command)
if err != nil {
    panic(err)
}
if !outcome.Committed {
    panic("commit did not reach quorum")
}

plans, err := cluster.ExecuteAll()
if err != nil {
    panic(err)
}
for _, id := range cluster.IDs() {
    fmt.Println(id, plans[id].Order, stores[id].Snapshot())
}
```

## Verification

```bash
go test ./epaxos -count=1
go test ./epaxos -race -count=1
go vet ./...
```

The key scenario tests are:

- `TestFastQuorumFormulaN3AndN5`: exact N=3/5 and asymmetric formula.
- `TestCrossDCMutualDependencyRingTarjanOrder`: interleaved cross-region
  PreAccept schedules create an A<->B SCC; all replicas order B before A.
- `TestFastCommittedRecoveryIsNeverOverturned`: higher-ballot recovery sees
  the Fast-Path `Committed` record and only replays Commit.
- `TestExplicitPreparePreAcceptedRecoveryConverges`: partial PreAccept state
  is merged, accepted, committed, and executed identically everywhere.
- `TestClusterFastPathN3AndN5` and
  `TestClusterSequentialConflictingCommandsFormDependencyOrder`: end-to-end
  quorum and replicated-state equivalence.
