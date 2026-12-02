// Package rca implements a zero-dependency distributed call-graph anomaly
// attribution and root-cause ranking core for AIOps observability platforms.
//
// The input is a timestamped directed call dependency graph. Call edges point
// from caller (upstream) to callee (downstream); faults propagate in the
// opposite direction, from a failing dependency back to its callers. Each
// node carries an error rate, a relative P99 latency deviation, a saturation
// ratio, an anomaly/alert onset timestamp and recent release/config change
// events.
//
// The analysis pipeline is:
//
//  1. Build the anomalous subgraph and run Tarjan strong-connected-component
//     (SCC) condensation so cyclic call rings cannot cause infinite walks.
//  2. Apply timestamp causal filtering: an inter-SCC edge is dropped when the
//     downstream callee anomaly started later than the upstream caller alert,
//     because such a "downstream noise edge" cannot explain the earlier alert.
//  3. Run a restarted random walk (a belief-propagation style score) along
//     call edges toward downstream dependencies, seeded by node severity.
//  4. Combine the walk score with intrinsic error/latency/saturation
//     evidence, a time-window-decayed change prior and causal onset ordering.
//  5. Penalise pure propagation intermediate nodes whose error signal is
//     fully explained by downstream error edges while their own latency
//     increment and saturation stay normal. Circular SCC-internal edges are
//     excluded from the explanation ratio to avoid self-justifying rings.
//  6. Emit a deterministic Top-K root-cause ranking with human-readable
//     evidence chains. Equal scores are broken by lexicographic node ID.
//
// The package uses only the Go standard library.
package rca
