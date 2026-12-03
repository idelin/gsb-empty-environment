// Package descheduler re-exports the descheduler implementation from the
// module root. It exists so callers can import a conventional package path,
// for example "prescreen.local/ps-6d43ac24c3/descheduler".
package descheduler

import core "prescreen.local/ps-6d43ac24c3"

const (
	DefaultCriticalPriority = core.DefaultCriticalPriority
	SystemCriticalPriority  = core.SystemCriticalPriority

	NoSchedule       = core.NoSchedule
	PreferNoSchedule = core.PreferNoSchedule
	NoExecute        = core.NoExecute

	TaintEffectNoSchedule       = core.TaintEffectNoSchedule
	TaintEffectPreferNoSchedule = core.TaintEffectPreferNoSchedule
	TaintEffectNoExecute        = core.TaintEffectNoExecute

	TolerationEqual    = core.TolerationEqual
	TolerationExists   = core.TolerationExists
	TolerationOpEqual  = core.TolerationOpEqual
	TolerationOpExists = core.TolerationOpExists

	LabelIn           = core.LabelIn
	LabelNotIn        = core.LabelNotIn
	LabelExists       = core.LabelExists
	LabelDoesNotExist = core.LabelDoesNotExist

	DoNotSchedule  = core.DoNotSchedule
	ScheduleAnyway = core.ScheduleAnyway

	StrategyLowNodeUtilization = core.StrategyLowNodeUtilization
	StrategyNodeTaints         = core.StrategyNodeTaints
	StrategyTopologySpread     = core.StrategyTopologySpread
)

var (
	ErrInvalidCluster = core.ErrInvalidCluster
	ErrInvalidConfig  = core.ErrInvalidConfig
)

type (
	Resources                = core.Resources
	ResourceThresholds       = core.ResourceThresholds
	Node                     = core.Node
	NodeInfo                 = core.NodeInfo
	TaintEffect              = core.TaintEffect
	Taint                    = core.Taint
	TolerationOperator       = core.TolerationOperator
	Toleration               = core.Toleration
	Pod                      = core.Pod
	PodInfo                  = core.PodInfo
	LabelSelectorOperator    = core.LabelSelectorOperator
	LabelSelectorRequirement = core.LabelSelectorRequirement
	LabelSelector            = core.LabelSelector
	TopologyAction           = core.TopologyAction
	TopologySpreadConstraint = core.TopologySpreadConstraint
	PodDisruptionBudget      = core.PodDisruptionBudget
	PDB                      = core.PDB
	Cluster                  = core.Cluster
	ClusterState             = core.ClusterState
	Strategy                 = core.Strategy
	LowNodeUtilizationConfig = core.LowNodeUtilizationConfig
	NodeTaintConfig          = core.NodeTaintConfig
	TopologySpreadConfig     = core.TopologySpreadConfig
	EvictionLimits           = core.EvictionLimits
	Config                   = core.Config
	Policy                   = core.Policy
	Eviction                 = core.Eviction
	BlockedEviction          = core.BlockedEviction
	Result                   = core.Result
	EvictionPlan             = core.EvictionPlan
	Planner                  = core.Planner
)

func NewCluster(nodes []Node, pods []Pod, budgets []PodDisruptionBudget) Cluster {
	return core.NewCluster(nodes, pods, budgets)
}

func DefaultConfig() Config {
	return core.DefaultConfig()
}

func Plan(cluster Cluster, config Config) (Result, error) {
	return core.Plan(cluster, config)
}

func BuildPlan(cluster Cluster, config Config) (Result, error) {
	return core.BuildPlan(cluster, config)
}

func PlanLowNodeUtilization(cluster Cluster, config LowNodeUtilizationConfig) (Result, error) {
	return core.PlanLowNodeUtilization(cluster, config)
}

func PlanNodeTaintViolations(cluster Cluster) (Result, error) {
	return core.PlanNodeTaintViolations(cluster)
}

func PlanTopologySpreadViolations(cluster Cluster) (Result, error) {
	return core.PlanTopologySpreadViolations(cluster)
}

func NewPlanner(config Config) *Planner {
	return core.NewPlanner(config)
}
