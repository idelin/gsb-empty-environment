// Package affinity implements a dependency-free Go implementation of
// Kubernetes-style PodAffinity and PodAntiAffinity filtering and weighted
// scoring for a cloud-native scheduler simulation.
//
// Only the Go standard library is used. The API mirrors the familiar
// core/v1 affinity vocabulary (PodAffinityTerm, WeightedPodAffinityTerm,
// RequiredDuringSchedulingIgnoredDuringExecution, ...) so that scheduling
// logic written against those concepts maps directly onto this package.
//
// # Evaluation model
//
// A Cluster contains Nodes (with labels), Namespaces (with labels) and Pods
// already bound to nodes. A Scheduler evaluates an incoming Pod against a
// candidate Node:
//
//   - Filter enforces every RequiredDuringSchedulingIgnoredDuringExecution
//     term of the incoming pod. A required affinity term is satisfied when at
//     least one peer pod matching the term scope exists in the topology
//     domain; a required anti-affinity term is satisfied only when no such
//     peer exists. A node that does not carry the term's topologyKey can never
//     host a required term and is rejected.
//   - Filter additionally performs the symmetric (bidirectional) check: the
//     candidate must not violate a RequiredPodAntiAffinity term declared by
//     any already running pod whose topology domain contains the candidate
//     node. This closes the trap where an existing replica repels the new pod
//     even though the new pod itself declares no rule.
//   - Score computes the weighted PreferredDuringSchedulingIgnoredDuringExecution
//     sum (affinity terms add weight per matching peer, anti-affinity terms
//     subtract) and NormalizeScores scales the result to the 0..100 range.
//
// Term scope is the union of term.Namespaces and the namespaces selected by
// term.NamespaceSelector; when both are absent the rule owner's own namespace
// is used. matchLabelKeys/mismatchLabelKeys augment the selector with
// key In/NotIn requirements whose values are looked up on the rule-owning
// pod, providing rolling-update version isolation.
//
// Use Scheduler.Filter for a single node decision, Scheduler.Schedule for
// filter+score placement, Scheduler.PlaceAll for sequential batch placement
// (the snapshot is updated after every bind), and VerifyPlacement for an
// independent post-placement zero-violation audit.
package affinity
