// Package descheduler builds safe, dry-run eviction plans for a live
// Kubernetes-like cluster.
//
// The package is deliberately self contained. It does not depend on
// k8s.io/api or k8s.io/apimachinery, which makes it suitable for an
// orchestrator that only has a small, serialized view of cluster state.
package descheduler

import (
	"fmt"
	"math"
	"strings"
)

const (
	// DefaultCriticalPriority is the priority used by Kubernetes system
	// critical pods. Pods at or above this priority are never evicted.
	DefaultCriticalPriority int32 = 2000000000

	// SystemCriticalPriority is an alias for DefaultCriticalPriority.
	SystemCriticalPriority = DefaultCriticalPriority
)

// Resources is a resource vector. CPU is measured in cores and Memory in
// bytes. Pods is primarily useful on node capacity; a running pod always
// consumes one pod slot regardless of the value in its request.
//
// The unit is irrelevant as long as nodes and pods use the same unit. For
// example, a caller may use CPU millicores and memory bytes.
type Resources struct {
	CPU    float64
	Memory float64
	Pods   int
}

// Add returns r+other.
func (r Resources) Add(other Resources) Resources {
	return Resources{
		CPU:    r.CPU + other.CPU,
		Memory: r.Memory + other.Memory,
		Pods:   r.Pods + other.Pods,
	}
}

// Sub returns r-other.
func (r Resources) Sub(other Resources) Resources {
	return Resources{
		CPU:    r.CPU - other.CPU,
		Memory: r.Memory - other.Memory,
		Pods:   r.Pods - other.Pods,
	}
}

// IsZero reports whether all resource dimensions are zero.
func (r Resources) IsZero() bool {
	return r.CPU == 0 && r.Memory == 0 && r.Pods == 0
}

// ResourceThresholds expresses low/high watermarks as percentages. A value
// greater than one is interpreted as a percentage (for example 20 means
// 20%). A value in [0,1] is interpreted as a fraction (0.2 also means 20%).
// A zero threshold disables that resource dimension.
type ResourceThresholds struct {
	CPU    float64
	Memory float64
	Pods   float64
}

// Node is the schedulable view of a cluster node.
type Node struct {
	Name string

	// Allocatable is the node capacity available to pods. Capacity is an
	// alias that is used for any dimension left zero in Allocatable.
	Allocatable Resources
	Capacity    Resources

	// Reserved accounts for non-pod usage or daemon workload that is not
	// present in Cluster.Pods.
	Reserved Resources

	// PodCapacity is a convenience alias for Allocatable.Pods.
	PodCapacity int

	Taints        []Taint
	Labels        map[string]string
	Unschedulable bool
}

// TaintEffect describes how a taint affects scheduling.
type TaintEffect string

const (
	NoSchedule       TaintEffect = "NoSchedule"
	PreferNoSchedule TaintEffect = "PreferNoSchedule"
	NoExecute        TaintEffect = "NoExecute"

	TaintEffectNoSchedule       = NoSchedule
	TaintEffectPreferNoSchedule = PreferNoSchedule
	TaintEffectNoExecute        = NoExecute
)

// Taint is a node taint.
type Taint struct {
	Key    string
	Value  string
	Effect TaintEffect
}

// TolerationOperator is either Equal (the default) or Exists.
type TolerationOperator string

const (
	TolerationEqual  TolerationOperator = "Equal"
	TolerationExists TolerationOperator = "Exists"

	TolerationOpEqual  = TolerationEqual
	TolerationOpExists = TolerationExists
)

// Toleration allows a pod to remain on, or be scheduled to, a tainted node.
// An empty Effect matches every taint effect.
type Toleration struct {
	Key               string
	Operator          TolerationOperator
	Value             string
	Effect            TaintEffect
	TolerationSeconds *int64
}

// Pod is the schedulable view of a pod.
type Pod struct {
	UID       string
	Name      string
	Namespace string
	NodeName  string

	Requests Resources
	Priority int32

	// These flags (and the matching OwnerKind values) identify pods that
	// must not be evicted by a descheduler.
	DaemonSet    bool
	MirrorPod    bool
	Mirror       bool
	LocalStorage bool
	Critical     bool
	OwnerKind    string

	// Unhealthy pods do not contribute to PDB healthy-pod headroom.
	Unhealthy bool

	Labels              map[string]string
	Tolerations         []Toleration
	NodeSelector        map[string]string
	TopologyConstraints []TopologySpreadConstraint
	// TopologySpreadConstraints is the Kubernetes-style alias for
	// TopologyConstraints. Both fields are merged by the planner.
	TopologySpreadConstraints []TopologySpreadConstraint
}

// LabelSelectorOperator is a Kubernetes label selector operator.
type LabelSelectorOperator string

const (
	LabelIn           LabelSelectorOperator = "In"
	LabelNotIn        LabelSelectorOperator = "NotIn"
	LabelExists       LabelSelectorOperator = "Exists"
	LabelDoesNotExist LabelSelectorOperator = "DoesNotExist"
)

// LabelSelectorRequirement is one match expression.
type LabelSelectorRequirement struct {
	Key      string
	Operator LabelSelectorOperator
	Values   []string
}

// LabelSelector represents Kubernetes matchLabels/matchExpressions. An
// empty selector matches every pod in the selected namespace.
type LabelSelector struct {
	MatchLabels      map[string]string
	MatchExpressions []LabelSelectorRequirement
}

// Matches reports whether labels satisfy the selector.
func (s LabelSelector) Matches(labels map[string]string) bool {
	for key, want := range s.MatchLabels {
		if got, ok := labels[key]; !ok || got != want {
			return false
		}
	}
	for _, expr := range s.MatchExpressions {
		got, exists := labels[expr.Key]
		switch expr.Operator {
		case LabelIn, "":
			if !exists || !containsString(expr.Values, got) {
				return false
			}
		case LabelNotIn:
			if !exists || containsString(expr.Values, got) {
				return false
			}
		case LabelExists:
			if !exists {
				return false
			}
		case LabelDoesNotExist:
			if exists {
				return false
			}
		default:
			return false
		}
	}
	return true
}

// TopologyAction mirrors PodTopologySpreadConstraint.WhenUnsatisfiable.
type TopologyAction string

const (
	DoNotSchedule  TopologyAction = "DoNotSchedule"
	ScheduleAnyway TopologyAction = "ScheduleAnyway"
)

// TopologySpreadConstraint describes a desired spread of pods over domains
// identified by TopologyKey.
//
// Namespace is optional. If empty, the constraint is evaluated once for
// every namespace containing matching pods. MaxSkew <= 0 is interpreted as
// 1, matching Kubernetes' requirement that maxSkew is a positive integer.
type TopologySpreadConstraint struct {
	Namespace         string
	MaxSkew           int
	TopologyKey       string
	WhenUnsatisfiable TopologyAction
	Selector          LabelSelector
	MinDomains        int
}

func (c TopologySpreadConstraint) maxSkew() int {
	if c.MaxSkew <= 0 {
		return 1
	}
	return c.MaxSkew
}

func (c TopologySpreadConstraint) isHard() bool {
	return c.WhenUnsatisfiable == "" || c.WhenUnsatisfiable == DoNotSchedule
}

// PodDisruptionBudget is a policy view of a Kubernetes PDB.
//
// Either absolute or percentage minAvailable/maxUnavailable values may be
// supplied. Percentages are normalized in the same way as resource
// thresholds (50 and 0.5 both mean 50%). If CurrentHealthySet is true or
// CurrentHealthy is non-zero, it is used directly; otherwise the planner
// derives it from the pod list.
// DisruptionsAllowed, when non-nil, is an explicit status value and is
// reconciled with the healthy-pod headroom before it is used.
type PodDisruptionBudget struct {
	Name      string
	Namespace string
	Selector  LabelSelector

	MinAvailable          int
	MaxUnavailable        int
	MinAvailablePercent   float64
	MaxUnavailablePercent float64
	// Set flags allow an explicit zero, most notably MaxUnavailable=0,
	// to be distinguished from an unset field.
	MinAvailableSet   bool
	MaxUnavailableSet bool

	ExpectedPods   int
	CurrentHealthy int
	// CurrentHealthySet distinguishes an explicitly observed zero from
	// "not supplied". Without it, zero means the value is derived from
	// Pod.Unhealthy flags.
	CurrentHealthySet  bool
	DesiredHealthy     int
	DisruptionsAllowed *int
}

// PDB is a short alias for PodDisruptionBudget.
type PDB = PodDisruptionBudget

// Cluster is an immutable, serialized snapshot of cluster state.
type Cluster struct {
	Nodes                     []Node
	Pods                      []Pod
	PodDisruptionBudgets      []PodDisruptionBudget
	TopologyConstraints       []TopologySpreadConstraint
	TopologySpreadConstraints []TopologySpreadConstraint
}

// NewCluster is a small convenience constructor.
func NewCluster(nodes []Node, pods []Pod, budgets []PodDisruptionBudget) Cluster {
	return Cluster{
		Nodes:                nodes,
		Pods:                 pods,
		PodDisruptionBudgets: budgets,
	}
}

// Strategy identifies a rebalancing strategy.
type Strategy string

const (
	StrategyLowNodeUtilization Strategy = "LowNodeUtilization"
	StrategyNodeTaints         Strategy = "RemovePodsViolatingNodeTaints"
	StrategyTopologySpread     Strategy = "RemovePodsViolatingTopologySpreadConstraint"
)

// LowNodeUtilizationConfig controls the low/high watermark strategy.
// If both threshold structs are entirely zero, defaults of 20% low and
// 50% high are used. High watermarks default to 50% for dimensions whose
// low watermark is explicitly configured.
type LowNodeUtilizationConfig struct {
	Enabled        bool
	LowThresholds  ResourceThresholds
	HighThresholds ResourceThresholds
}

// NodeTaintConfig controls taint-violation evictions.
type NodeTaintConfig struct {
	Enabled bool
	// IncludePreferNoSchedule treats PreferNoSchedule taints as
	// violations. It is false by default because those taints do not
	// prevent scheduling.
	IncludePreferNoSchedule bool
}

// TopologySpreadConfig controls topology-spread evictions.
type TopologySpreadConfig struct {
	Enabled bool
	// IncludeSoftConstraints enables evictions for ScheduleAnyway
	// constraints. Hard (DoNotSchedule) constraints are always enforced.
	IncludeSoftConstraints bool
}

// EvictionLimits caps the number of planned evictions in one cycle.
// Zero means unlimited. Limits apply across all strategies.
type EvictionLimits struct {
	MaxPerNode      int
	MaxPerNamespace int
	MaxTotal        int
}

// Config is the complete planner configuration.
//
// The two bool fields are compatibility aliases for the corresponding
// strategy configs. Setting either one enables the strategy.
type Config struct {
	LowNodeUtilization LowNodeUtilizationConfig
	NodeTaints         NodeTaintConfig
	TopologySpread     TopologySpreadConfig

	RemovePodsViolatingNodeTaints               bool
	RemovePodsViolatingTopologySpreadConstraint bool

	Limits           EvictionLimits
	CriticalPriority int32
	StrategyOrder    []Strategy

	// CooldownCycles is honored only by Planner.Plan. A pod selected in
	// the current cycle cannot be selected again for this many subsequent
	// cycles. Zero disables the history check.
	CooldownCycles int
}

// Policy is an alias for Config.
type Policy = Config

// EvictionPlan is an alias for Result.
type EvictionPlan = Result

// NodeInfo is an alias for Node.
type NodeInfo = Node

// PodInfo is an alias for Pod.
type PodInfo = Pod

// ClusterState is an alias for Cluster.
type ClusterState = Cluster

// DefaultConfig enables all three strategies with conservative watermarks.
func DefaultConfig() Config {
	return Config{
		LowNodeUtilization: LowNodeUtilizationConfig{
			Enabled:        true,
			LowThresholds:  ResourceThresholds{CPU: 20, Memory: 20, Pods: 20},
			HighThresholds: ResourceThresholds{CPU: 50, Memory: 50, Pods: 50},
		},
		NodeTaints:     NodeTaintConfig{Enabled: true},
		TopologySpread: TopologySpreadConfig{Enabled: true},
	}
}

// Eviction describes one safe, planned eviction.
type Eviction struct {
	PodUID     string
	PodName    string
	Namespace  string
	NodeName   string
	TargetNode string
	Strategy   Strategy
	Requests   Resources
}

// BlockedEviction records a candidate that a strategy considered but did
// not select because of a safety rule.
type BlockedEviction struct {
	PodUID    string
	PodName   string
	Namespace string
	NodeName  string
	Strategy  Strategy
	Reason    string
}

// Result is a dry-run rebalancing plan.
type Result struct {
	Evictions []Eviction
	Blocked   []BlockedEviction
	Warnings  []string
}

// Empty reports whether the plan contains no eviction.
func (r Result) Empty() bool {
	return len(r.Evictions) == 0
}

func containsString(values []string, want string) bool {
	for _, value := range values {
		if value == want {
			return true
		}
	}
	return false
}

func (n Node) resourceCapacity() Resources {
	c := n.Allocatable
	if c.CPU == 0 {
		c.CPU = n.Capacity.CPU
	}
	if c.Memory == 0 {
		c.Memory = n.Capacity.Memory
	}
	if c.Pods == 0 {
		c.Pods = n.Capacity.Pods
	}
	if c.Pods == 0 {
		c.Pods = n.PodCapacity
	}
	return c
}

func (p Pod) identity() string {
	if p.UID != "" {
		return p.UID
	}
	if p.Namespace != "" {
		return p.Namespace + "/" + p.Name
	}
	return p.Name
}

func (p Pod) exempt(criticalPriority int32) (bool, string) {
	if p.DaemonSet || strings.EqualFold(p.OwnerKind, "DaemonSet") {
		return true, "daemonset pod"
	}
	if p.MirrorPod || p.Mirror || strings.EqualFold(p.OwnerKind, "MirrorPod") {
		return true, "mirror pod"
	}
	if p.LocalStorage {
		return true, "pod owns local storage"
	}
	if p.Critical {
		return true, "pod is explicitly critical"
	}
	threshold := criticalPriority
	if threshold <= 0 {
		threshold = DefaultCriticalPriority
	}
	if p.Priority >= threshold {
		return true, "critical priority"
	}
	return false, ""
}

func (p Pod) tolerates(taint Taint) bool {
	for _, tol := range p.Tolerations {
		if tol.Effect != "" && tol.Effect != "*" && tol.Effect != taint.Effect {
			continue
		}
		op := tol.Operator
		if op == "" {
			op = TolerationEqual
		}
		switch op {
		case TolerationExists:
			if tol.Key == "" || tol.Key == taint.Key {
				return true
			}
		case TolerationEqual, "":
			if tol.Key != taint.Key {
				continue
			}
			if tol.Value == "" || tol.Value == taint.Value {
				return true
			}
		}
	}
	return false
}

func (p Pod) blocksOnTaint(taints []Taint, includePreferNoSchedule bool) bool {
	for _, taint := range taints {
		effect := taint.Effect
		if effect == "" {
			effect = NoSchedule
		}
		if effect == PreferNoSchedule && !includePreferNoSchedule {
			continue
		}
		effectiveTaint := taint
		effectiveTaint.Effect = effect
		if !p.tolerates(effectiveTaint) {
			return true
		}
	}
	return false
}

func normalizeFraction(value float64) float64 {
	if value > 1 {
		return value / 100
	}
	return value
}

func percentCeil(value float64, total int) int {
	if value <= 0 || total <= 0 {
		return 0
	}
	return int(math.Ceil(float64(total) * normalizeFraction(value)))
}

func validateCluster(cluster Cluster) error {
	if len(cluster.Nodes) == 0 {
		return fmt.Errorf("%w: cluster has no nodes", ErrInvalidCluster)
	}

	nodes := make(map[string]struct{}, len(cluster.Nodes))
	for index, node := range cluster.Nodes {
		if strings.TrimSpace(node.Name) == "" {
			return fmt.Errorf("%w: node %d has an empty name", ErrInvalidCluster, index)
		}
		if _, ok := nodes[node.Name]; ok {
			return fmt.Errorf("%w: duplicate node %q", ErrInvalidCluster, node.Name)
		}
		nodes[node.Name] = struct{}{}
		if node.Allocatable.CPU < 0 || node.Allocatable.Memory < 0 || node.Allocatable.Pods < 0 ||
			node.Capacity.CPU < 0 || node.Capacity.Memory < 0 || node.Capacity.Pods < 0 ||
			node.Reserved.CPU < 0 || node.Reserved.Memory < 0 || node.Reserved.Pods < 0 ||
			node.PodCapacity < 0 {
			return fmt.Errorf("%w: node %q has negative capacity or reservation", ErrInvalidCluster, node.Name)
		}
	}

	pods := make(map[string]struct{}, len(cluster.Pods))
	for index, pod := range cluster.Pods {
		if pod.Name == "" {
			return fmt.Errorf("%w: pod %d has an empty name", ErrInvalidCluster, index)
		}
		id := pod.identity()
		if _, ok := pods[id]; ok {
			return fmt.Errorf("%w: duplicate pod identity %q", ErrInvalidCluster, id)
		}
		pods[id] = struct{}{}
		if pod.NodeName != "" {
			if _, ok := nodes[pod.NodeName]; !ok {
				return fmt.Errorf("%w: pod %q refers to unknown node %q", ErrInvalidCluster, id, pod.NodeName)
			}
		}
		if pod.Requests.CPU < 0 || pod.Requests.Memory < 0 || pod.Requests.Pods < 0 {
			return fmt.Errorf("%w: pod %q has negative resource requests", ErrInvalidCluster, id)
		}
	}

	for _, budget := range cluster.PodDisruptionBudgets {
		if budget.MinAvailable < 0 || budget.MaxUnavailable < 0 ||
			budget.MinAvailablePercent < 0 || budget.MaxUnavailablePercent < 0 {
			return fmt.Errorf("%w: PDB %q has a negative availability value", ErrInvalidCluster, budget.Name)
		}
	}

	for _, constraint := range cluster.TopologyConstraints {
		if strings.TrimSpace(constraint.TopologyKey) == "" {
			return fmt.Errorf("%w: topology constraint has an empty topology key", ErrInvalidCluster)
		}
	}
	for _, constraint := range cluster.TopologySpreadConstraints {
		if strings.TrimSpace(constraint.TopologyKey) == "" {
			return fmt.Errorf("%w: topology constraint has an empty topology key", ErrInvalidCluster)
		}
	}
	for _, pod := range cluster.Pods {
		for _, constraints := range [][]TopologySpreadConstraint{pod.TopologyConstraints, pod.TopologySpreadConstraints} {
			for _, constraint := range constraints {
				if strings.TrimSpace(constraint.TopologyKey) == "" {
					return fmt.Errorf("%w: pod %q has a topology constraint with an empty topology key", ErrInvalidCluster, pod.identity())
				}
			}
		}
	}
	return nil
}

func validateConfig(config Config) error {
	if config.Limits.MaxPerNode < 0 || config.Limits.MaxPerNamespace < 0 || config.Limits.MaxTotal < 0 {
		return fmt.Errorf("%w: eviction limits cannot be negative", ErrInvalidConfig)
	}
	if config.CooldownCycles < 0 {
		return fmt.Errorf("%w: cooldown cycles cannot be negative", ErrInvalidConfig)
	}
	if config.CriticalPriority < 0 {
		return fmt.Errorf("%w: critical priority cannot be negative", ErrInvalidConfig)
	}

	for _, strategy := range config.StrategyOrder {
		switch strategy {
		case StrategyLowNodeUtilization, StrategyNodeTaints, StrategyTopologySpread:
		default:
			return fmt.Errorf("%w: unknown strategy %q", ErrInvalidConfig, strategy)
		}
	}

	if effectiveLowNodeConfig(config).Enabled || strategyInOrder(config, StrategyLowNodeUtilization) {
		low, high := effectiveThresholds(effectiveLowNodeConfig(config))
		for name, pair := range map[string][2]float64{
			"cpu":    {low.CPU, high.CPU},
			"memory": {low.Memory, high.Memory},
			"pods":   {low.Pods, high.Pods},
		} {
			if math.IsNaN(pair[0]) || math.IsInf(pair[0], 0) || pair[0] < 0 || pair[0] > 1 {
				return fmt.Errorf("%w: low %s threshold must be within [0,100%%]", ErrInvalidConfig, name)
			}
			if math.IsNaN(pair[1]) || math.IsInf(pair[1], 0) || pair[1] < 0 || pair[1] > 1 {
				return fmt.Errorf("%w: high %s threshold must be within [0,100%%]", ErrInvalidConfig, name)
			}
			if pair[0] > 0 && pair[1] <= pair[0] {
				return fmt.Errorf("%w: high %s threshold must be greater than low threshold", ErrInvalidConfig, name)
			}
		}
	}
	return nil
}

func strategyInOrder(config Config, strategy Strategy) bool {
	for _, ordered := range config.StrategyOrder {
		if ordered == strategy {
			return true
		}
	}
	return false
}

func effectiveLowNodeConfig(config Config) LowNodeUtilizationConfig {
	cfg := config.LowNodeUtilization
	if !cfg.Enabled {
		return cfg
	}
	low, high := effectiveThresholds(cfg)
	cfg.LowThresholds = low
	cfg.HighThresholds = high
	return cfg
}

func effectiveThresholds(cfg LowNodeUtilizationConfig) (ResourceThresholds, ResourceThresholds) {
	low := cfg.LowThresholds
	if low == (ResourceThresholds{}) {
		low = ResourceThresholds{CPU: 20, Memory: 20, Pods: 20}
	}
	high := cfg.HighThresholds
	if high == (ResourceThresholds{}) {
		high = ResourceThresholds{CPU: 50, Memory: 50, Pods: 50}
	} else {
		if high.CPU == 0 && low.CPU > 0 {
			high.CPU = 50
		}
		if high.Memory == 0 && low.Memory > 0 {
			high.Memory = 50
		}
		if high.Pods == 0 && low.Pods > 0 {
			high.Pods = 50
		}
	}
	return ResourceThresholds{
		CPU:    normalizeFraction(low.CPU),
		Memory: normalizeFraction(low.Memory),
		Pods:   normalizeFraction(low.Pods),
	}, ResourceThresholds{
		CPU:    normalizeFraction(high.CPU),
		Memory: normalizeFraction(high.Memory),
		Pods:   normalizeFraction(high.Pods),
	}
}

func cloneStrings(values map[string]string) map[string]string {
	if values == nil {
		return nil
	}
	out := make(map[string]string, len(values))
	for key, value := range values {
		out[key] = value
	}
	return out
}
