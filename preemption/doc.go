// Package preemption implements deterministic priority-based preemption
// decisions for an embeddable scheduling control plane using only the Go
// standard library.
//
// Decide performs eligibility checks, solves the Reprieve victim set for each
// candidate node, protects higher-priority nominated reservations, and returns
// the canonical Plan. SolveNode exposes the single-node Reprieve algorithm,
// while PickOneNodeForPreemption applies the Kubernetes-compatible five-level
// candidate selection order.
package preemption
