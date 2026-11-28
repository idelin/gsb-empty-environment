// Package raft implements a deterministic, in-memory Raft state machine for a
// distributed storage control plane.
//
// The package performs no I/O and starts no goroutines. A driver advances the
// logical clock with Tick, injects messages with Step, drains output with
// Ready, sends Ready.Messages over its own transport, applies
// Ready.CommittedEntries (or Ready.Snapshot) to its state machine, and calls
// Advance.
//
//	rd := n.Ready()
//	for _, m := range rd.Messages {
//		transport.Send(m)
//	}
//	for _, e := range rd.CommittedEntries {
//		stateMachine.Apply(e)
//	}
//	n.Advance(rd)
//
// Key safety properties implemented here:
//
//   - A leader commits entries from an earlier term only indirectly, by first
//     committing an entry from its own term (the NoOp appended at election).
//   - PreVote probes never increase the local term, and a node with a live
//     leader heartbeat lease rejects them. CheckQuorum removes a leader that
//     can no longer reach a quorum of its effective configuration.
//   - Membership changes use two-phase joint consensus
//     (C_old -> C_old,new -> C_new). The newest configuration entry in the log
//     is effective, even if uncommitted; truncating it therefore rolls back to
//     the preceding configuration. Every vote and commit during a joint
//     configuration needs a majority of both C_old and C_new.
//   - Only one membership change may be in flight. A leader that commits a
//     C_new not containing itself steps down immediately.
//   - ReadIndex is blocked until the new leader has committed a NoOp from its
//     own term. It records the commit index at request arrival, confirms
//     leadership with a heartbeat round against the effective configuration
//     (both majorities when joint), and releases the read only after
//     appliedIndex reaches that index.
//   - Learners replicate but never vote. InstallSnapshot carries the
//     configuration effective at the snapshot index, so a lagging learner
//     keeps a joint configuration intact.
package raft
