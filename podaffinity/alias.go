// Package podaffinity is a thin import-path mirror of the root affinity
// package. It exists so callers that prefer the conventional
// ".../podaffinity" import path can use the exact same implementation via
// type aliases and forwarding helpers; there is no duplicated logic.
package podaffinity

import "prescreen.local/ps-cff52e62a0"

// Label selector types.
type (
	LabelSelectorOperator    = affinity.LabelSelectorOperator
	LabelSelectorRequirement = affinity.LabelSelectorRequirement
	LabelSelector            = affinity.LabelSelector
	PodAffinityTerm          = affinity.PodAffinityTerm
	WeightedPodAffinityTerm  = affinity.WeightedPodAffinityTerm
	PodAffinity              = affinity.PodAffinity
	PodAntiAffinity          = affinity.PodAntiAffinity
	Affinity                 = affinity.Affinity
	Node                     = affinity.Node
	Namespace                = affinity.Namespace
	PodPhase                 = affinity.PodPhase
	Pod                      = affinity.Pod
	Cluster                  = affinity.Cluster
	Scheduler                = affinity.Scheduler
	Placement                = affinity.Placement
	Plan                     = affinity.Plan
	FilterResult             = affinity.FilterResult
	Rejection                = affinity.Rejection
	RejectionReason          = affinity.RejectionReason
	RuleDirection            = affinity.RuleDirection
	NodeScore                = affinity.NodeScore
	Violation                = affinity.Violation
	ViolationKind            = affinity.ViolationKind
	NoFeasibleNodeError      = affinity.NoFeasibleNodeError
)

// Constants forwarded from the root package.
const (
	LabelSelectorOpIn           = affinity.LabelSelectorOpIn
	LabelSelectorOpNotIn        = affinity.LabelSelectorOpNotIn
	LabelSelectorOpExists       = affinity.LabelSelectorOpExists
	LabelSelectorOpDoesNotExist = affinity.LabelSelectorOpDoesNotExist

	PodPhasePending   = affinity.PodPhasePending
	PodPhaseRunning   = affinity.PodPhaseRunning
	PodPhaseSucceeded = affinity.PodPhaseSucceeded
	PodPhaseFailed    = affinity.PodPhaseFailed
	DefaultNamespace  = affinity.DefaultNamespace
	MaxScore          = affinity.MaxScore

	ReasonUnknownNode                  = affinity.ReasonUnknownNode
	ReasonNilPod                       = affinity.ReasonNilPod
	ReasonMissingTopologyKey           = affinity.ReasonMissingTopologyKey
	ReasonRequiredAffinityUnsatisfied  = affinity.ReasonRequiredAffinityUnsatisfied
	ReasonRequiredAntiAffinityConflict = affinity.ReasonRequiredAntiAffinityConflict
	ReasonReverseAntiAffinityConflict  = affinity.ReasonReverseAntiAffinityConflict

	DirectionSelf    = affinity.DirectionSelf
	DirectionReverse = affinity.DirectionReverse

	ViolationUnboundPod          = affinity.ViolationUnboundPod
	ViolationUnknownNode         = affinity.ViolationUnknownNode
	ViolationMissingTopologyKey  = affinity.ViolationMissingTopologyKey
	ViolationAffinityUnsatisfied = affinity.ViolationAffinityUnsatisfied
	ViolationAntiConflict        = affinity.ViolationAntiConflict
	ViolationReverseAnti         = affinity.ViolationReverseAnti
)

// NewLabelSelector forwards to affinity.NewLabelSelector.
func NewLabelSelector(matchLabels map[string]string) *LabelSelector {
	return affinity.NewLabelSelector(matchLabels)
}

// NewScheduler forwards to affinity.NewScheduler.
func NewScheduler(cluster *Cluster) *Scheduler {
	return affinity.NewScheduler(cluster)
}

// PlaceAll forwards to affinity.PlaceAll.
func PlaceAll(cluster *Cluster, pods []Pod) (*Plan, error) {
	return affinity.PlaceAll(cluster, pods)
}

// VerifyPlacement forwards to affinity.VerifyPlacement.
func VerifyPlacement(cluster *Cluster) []Violation {
	return affinity.VerifyPlacement(cluster)
}

// NormalizeScores forwards to affinity.NormalizeScores.
func NormalizeScores(raw map[string]int) map[string]int {
	return affinity.NormalizeScores(raw)
}

// MatchesSelector forwards to affinity.MatchesSelector.
func MatchesSelector(selector *LabelSelector, labels map[string]string) bool {
	return affinity.MatchesSelector(selector, labels)
}

// EffectiveSelector forwards to affinity.EffectiveSelector.
func EffectiveSelector(term PodAffinityTerm, owner *Pod) *LabelSelector {
	return affinity.EffectiveSelector(term, owner)
}

// HasTopology forwards to affinity.HasTopology.
func HasTopology(node Node, topologyKey string) bool {
	return affinity.HasTopology(node, topologyKey)
}

// EffectiveWeight forwards to affinity.EffectiveWeight.
func EffectiveWeight(weight int) int {
	return affinity.EffectiveWeight(weight)
}
