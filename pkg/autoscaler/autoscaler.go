// Package autoscaler is an alternate import path for the decision planner.
package autoscaler

import root "prescreen.local/ps-6d89063d8b"

type (
	Resources                = root.Resources
	TaintEffect              = root.TaintEffect
	Taint                    = root.Taint
	Toleration               = root.Toleration
	PodPhase                 = root.PodPhase
	Node                     = root.Node
	NodeTemplate             = root.NodeTemplate
	NodeGroup                = root.NodeGroup
	Pod                      = root.Pod
	Affinity                 = root.Affinity
	NodeAffinity             = root.NodeAffinity
	PreferredSchedulingTerm  = root.PreferredSchedulingTerm
	NodeSelectorTerm         = root.NodeSelectorTerm
	NodeSelectorRequirement  = root.NodeSelectorRequirement
	LabelSelector            = root.LabelSelector
	PodAffinityTerm          = root.PodAffinityTerm
	TopologySpreadConstraint = root.TopologySpreadConstraint
	PodDisruptionBudget      = root.PodDisruptionBudget
	Cluster                  = root.Cluster
	PodRejection             = root.PodRejection
	Expander                 = root.Expander
	ScaleUpOptions           = root.ScaleUpOptions
	GroupEstimate            = root.GroupEstimate
	ScaleUpPlan              = root.ScaleUpPlan
	UnschedulablePod         = root.UnschedulablePod
	CooldownConfig           = root.CooldownConfig
	CooldownState            = root.CooldownState
	ScaleDownState           = root.ScaleDownState
	NodeBlock                = root.NodeBlock
	ScaleDownOptions         = root.ScaleDownOptions
	ReplayResult             = root.ReplayResult
	ScaleDownPlan            = root.ScaleDownPlan
)

const (
	TaintNoSchedule       = root.TaintNoSchedule
	TaintPreferNoSchedule = root.TaintPreferNoSchedule
	TaintNoExecute        = root.TaintNoExecute

	PodPending   = root.PodPending
	PodRunning   = root.PodRunning
	PodSucceeded = root.PodSucceeded
	PodFailed    = root.PodFailed

	ControllerDaemonSet   = root.ControllerDaemonSet
	ControllerReplicaSet  = root.ControllerReplicaSet
	ControllerStatefulSet = root.ControllerStatefulSet

	RejectNotPending       = root.RejectNotPending
	RejectDaemonSet        = root.RejectDaemonSet
	RejectMirrorPod        = root.RejectMirrorPod
	RejectUnfixableBlocker = root.RejectUnfixableBlocker
	RejectNoNodeGroup      = root.RejectNoNodeGroup

	ExpanderOptimal    = root.ExpanderOptimal
	ExpanderBestFit    = root.ExpanderBestFit
	ExpanderLeastWaste = root.ExpanderLeastWaste
	ExpanderPrice      = root.ExpanderPrice
	ExpanderMostPods   = root.ExpanderMostPods
	ExpanderRandom     = root.ExpanderRandom

	BlockNotUnneeded    = root.BlockNotUnneeded
	BlockUnneededTime   = root.BlockUnneededTime
	BlockCooldown       = root.BlockCooldown
	BlockLocalStorage   = root.BlockLocalStorage
	BlockOrphanPod      = root.BlockOrphanPod
	BlockMirrorPod      = root.BlockMirrorPod
	BlockPDB            = root.BlockPDB
	BlockReplayConflict = root.BlockReplayConflict
	BlockMaxNodes       = root.BlockMaxNodes
	BlockUnknownNode    = root.BlockUnknownNode
	BlockPendingPods    = root.BlockPendingPods
	BlockMinGroupSize   = root.BlockMinGroupSize
)

var (
	PlanScaleUp             = root.PlanScaleUp
	EstimateScaleUp         = root.EstimateScaleUp
	SimulateScaleUp         = root.SimulateScaleUp
	ScaleUp                 = root.ScaleUp
	PlanScaleUpForGroups    = root.PlanScaleUpForGroups
	PlanScaleUpWithNodes    = root.PlanScaleUpWithNodes
	FilterPendingPods       = root.FilterPendingPods
	DefaultScaleUpOptions   = root.DefaultScaleUpOptions
	PlanScaleDown           = root.PlanScaleDown
	PlanScaleDownAt         = root.PlanScaleDownAt
	ScaleDown               = root.ScaleDown
	ReplayScaleDown         = root.ReplayScaleDown
	SimulateScaleDown       = root.SimulateScaleDown
	DefaultScaleDownOptions = root.DefaultScaleDownOptions
	NewCooldownState        = root.NewCooldownState
	NewScaleDownState       = root.NewScaleDownState
	NewStateMachine         = root.NewStateMachine
)
