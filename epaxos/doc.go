// Package epaxos provides a deterministic, standard-library-only EPaxos
// consensus and execution adjudication kernel.
//
// The package is intentionally split into three layers:
//
//   - Conflict and quorum rules: Command/Key conflict detection,
//     Fast-Path attribute equality, and Fast/Slow quorum sizes.
//   - Protocol state machine: PreAccept, Accept, Commit, and explicit
//     Prepare recovery adjudication.
//   - Deterministic execution: Tarjan SCC discovery plus a total
//     (Seq, InstanceID) ordering for every committed instance.
//
// The in-memory Cluster harness is useful for tests and for embedding the
// protocol in a local simulation. Production deployments can supply their
// own transport while calling the same Node handler and pure adjudication
// functions.
package epaxos
