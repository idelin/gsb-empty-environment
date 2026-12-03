// Package autoscaler re-exports the cluster-autoscaler decision planner from
// the autoscaler subpackage. It exists so the module root is directly
// importable as well as the canonical subpackage path.
package autoscaler

import core "prescreen.local/ps-6d89063d8b/autoscaler"

type (
	Resources                = core.Resources
	TaintEffect              = core.TaintEffect
	Taint                    = core.Taint
	Toleration               = core.Toleration
	PodPhase                 = core.PodPhase
	Node                     = core.Node
	NodeTemplate             = core.NodeTemplate
	NodeGroup                = core.NodeGroup
	Pod                      = core.Pod
	Affinity                 = core.Affinity
	NodeAffinity             = core.NodeAffinity
	PreferredSchedulingTerm  = core.PreferredSchedulingTerm
	NodeSelectorTerm         = core.NodeSelectorTerm
	NodeSelectorRequirement  = core.NodeSelectorRequirement
	LabelSelector            = core.LabelSelector
	PodAffinityTerm          = core.PodAffinityTerm
	TopologySpreadConstraint = core.TopologySpreadConstraint
	PodDisruptionBudget      = core.PodDisruptionBudget
	Cluster                  = core.Cluster
	PodRejection             = core.PodRejection
	Expander                 = core.Expander
	ScaleUpOptions           = core.ScaleUpOptions
	GroupEstimate            = core.GroupEstimate
	ScaleUpPlan              = core.ScaleUpPlan
	UnschedulablePod         = core.UnschedulablePod
	CooldownConfig           = core.CooldownConfig
	CooldownState            = core.CooldownState
	ScaleDownState           = core.ScaleDownState
	StateMachine             = core.StateMachine
	NodeBlock                = core.NodeBlock
	ScaleDownOptions         = core.ScaleDownOptions
	ReplayResult             = core.ReplayResult
	ScaleDownPlan            = core.ScaleDownPlan
)

const (
	TaintNoSchedule       = core.TaintNoSchedule
	TaintPreferNoSchedule = core.TaintPreferNoSchedule
	TaintNoExecute        = core.TaintNoExecute

	PodPending   = core.PodPending
	PodRunning   = core.PodRunning
	PodSucceeded = core.PodSucceeded
	PodFailed    = core.PodFailed

	ControllerDaemonSet   = core.ControllerDaemonSet
	ControllerReplicaSet  = core.ControllerReplicaSet
	ControllerStatefulSet = core.ControllerStatefulSet

	RejectNotPending       = core.RejectNotPending
	RejectDaemonSet        = core.RejectDaemonSet
	RejectMirrorPod        = core.RejectMirrorPod
	RejectUnfixableBlocker = core.RejectUnfixableBlocker
	RejectNoNodeGroup      = core.RejectNoNodeGroup

	ExpanderOptimal    = core.ExpanderOptimal
	ExpanderBestFit    = core.ExpanderBestFit
	ExpanderLeastWaste = core.ExpanderLeastWaste
	ExpanderPrice      = core.ExpanderPrice
	ExpanderMostPods   = core.ExpanderMostPods
	ExpanderRandom     = core.ExpanderRandom

	BlockNotUnneeded    = core.BlockNotUnneeded
	BlockUnneededTime   = core.BlockUnneededTime
	BlockCooldown       = core.BlockCooldown
	BlockLocalStorage   = core.BlockLocalStorage
	BlockOrphanPod      = core.BlockOrphanPod
	BlockMirrorPod      = core.BlockMirrorPod
	BlockPDB            = core.BlockPDB
	BlockReplayConflict = core.BlockReplayConflict
	BlockMaxNodes       = core.BlockMaxNodes
	BlockUnknownNode    = core.BlockUnknownNode
	BlockPendingPods    = core.BlockPendingPods
	BlockMinGroupSize   = core.BlockMinGroupSize
)

var (
	PlanScaleUp             = core.PlanScaleUp
	EstimateScaleUp         = core.EstimateScaleUp
	SimulateScaleUp         = core.SimulateScaleUp
	ScaleUp                 = core.ScaleUp
	PlanScaleUpForGroups    = core.PlanScaleUpForGroups
	PlanScaleUpWithNodes    = core.PlanScaleUpWithNodes
	FilterPendingPods       = core.FilterPendingPods
	DefaultScaleUpOptions   = core.DefaultScaleUpOptions
	PlanScaleDown           = core.PlanScaleDown
	PlanScaleDownAt         = core.PlanScaleDownAt
	ScaleDown               = core.ScaleDown
	ReplayScaleDown         = core.ReplayScaleDown
	SimulateScaleDown       = core.SimulateScaleDown
	DefaultScaleDownOptions = core.DefaultScaleDownOptions
	NewCooldownState        = core.NewCooldownState
	NewScaleDownState       = core.NewScaleDownState
	NewStateMachine         = core.NewStateMachine
)
