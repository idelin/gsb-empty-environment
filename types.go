// Package scheduler provides a small, dependency-free scheduling core for
// multi-dimensional resources, gang scheduling, topology spread constraints,
// and PDB-aware preemption.
//
// Resource quantities are integers. Callers choose the unit (for example
// milli-CPU, bytes, or whole GPU devices); the scheduler only compares and
// sums the values.
package scheduler

import (
	"errors"
	"fmt"
	"sort"
	"strings"
)

const (
	ResourceCPU    = "cpu"
	ResourceMemory = "memory"
	ResourceGPU    = "nvidia.com/gpu"
)

var (
	// ErrUnschedulable is returned when no node can satisfy a pod.
	ErrUnschedulable = errors.New("pod is unschedulable")
	// ErrGangUnschedulable is returned when a gang cannot be placed atomically.
	ErrGangUnschedulable = errors.New("pod group is unschedulable")
	// ErrPreemptionNotNeeded is returned when the preemptor is already schedulable.
	ErrPreemptionNotNeeded = errors.New("preemption is not needed")
	// ErrPreemptionImpossible is returned when no safe victim set exists.
	ErrPreemptionImpossible = errors.New("no safe preemption plan exists")
	// ErrSearchLimit is returned when a bounded combinatorial search is exhausted.
	ErrSearchLimit = errors.New("scheduler search limit exceeded")
)

// ResourceList maps a resource name to a non-negative integer quantity.
type ResourceList map[string]int64

// Clone returns an independent copy of the resource list.
func (r ResourceList) Clone() ResourceList {
	if r == nil {
		return nil
	}
	out := make(ResourceList, len(r))
	for name, quantity := range r {
		out[name] = quantity
	}
	return out
}

// Add adds every quantity in other to r.
func (r ResourceList) Add(other ResourceList) {
	for name, quantity := range other {
		r[name] += quantity
	}
}

// Sub subtracts every quantity in other from r.
func (r ResourceList) Sub(other ResourceList) {
	for name, quantity := range other {
		r[name] -= quantity
	}
}

// Covers reports whether r has at least the requested quantity of every
// resource in required.
func (r ResourceList) Covers(required ResourceList) bool {
	for name, quantity := range required {
		if quantity > 0 && r[name] < quantity {
			return false
		}
	}
	return true
}

// Copy returns an independent copy of the resource list.
func (r ResourceList) Copy() ResourceList {
	return r.Clone()
}

// TaintEffect controls when a taint blocks or penalizes scheduling.
type TaintEffect string

const (
	TaintNoSchedule       TaintEffect = "NoSchedule"
	TaintPreferNoSchedule TaintEffect = "PreferNoSchedule"
	TaintNoExecute        TaintEffect = "NoExecute"
)

// Taint is a node restriction.
type Taint struct {
	Key    string
	Value  string
	Effect TaintEffect
}

// TolerationOperator controls how a toleration value is matched.
type TolerationOperator string

const (
	TolerationEqual  TolerationOperator = "Equal"
	TolerationExists TolerationOperator = "Exists"
)

// Toleration allows a pod to be placed on a node carrying a matching taint.
// An empty Effect matches every effect. Exists with an empty Key matches every
// taint.
type Toleration struct {
	Key      string
	Operator TolerationOperator
	Value    string
	Effect   TaintEffect
}

// Node is a schedulable machine in the snapshot. Allocated is non-pod
// overhead already consumed on the node; pod requests in Cluster.Pods are
// added to it when calculating free capacity.
type Node struct {
	Name          string
	Labels        map[string]string
	Allocatable   ResourceList
	Allocated     ResourceList
	Taints        []Taint
	Unschedulable bool
}

// Clone returns a deep copy of the node.
func (n Node) Clone() Node {
	out := n
	out.Labels = cloneStringMap(n.Labels)
	out.Allocatable = n.Allocatable.Clone()
	out.Allocated = n.Allocated.Clone()
	if n.Taints != nil {
		out.Taints = append([]Taint(nil), n.Taints...)
	}
	return out
}

// Pod is the scheduling unit. A non-empty NodeName means the pod is already
// assigned and consumes resources.
type Pod struct {
	Name                      string
	Namespace                 string
	Labels                    map[string]string
	Priority                  int32
	Resources                 ResourceList
	NodeName                  string
	GroupName                 string
	Tolerations               []Toleration
	NodeSelector              map[string]string
	Affinity                  *Affinity
	TopologySpreadConstraints []TopologySpreadConstraint

	// Terminating pods are ignored for scheduling capacity and PDB health.
	// They are still present in the snapshot for observability.
	Terminating bool
}

// Key returns a namespace-qualified identity suitable for deterministic
// ordering and victim matching.
func (p Pod) Key() string {
	if p.Namespace == "" {
		return p.Name
	}
	return p.Namespace + "/" + p.Name
}

// Clone returns a deep copy of the pod.
func (p Pod) Clone() Pod {
	out := p
	out.Labels = cloneStringMap(p.Labels)
	out.Resources = p.Resources.Clone()
	if p.Tolerations != nil {
		out.Tolerations = append([]Toleration(nil), p.Tolerations...)
	}
	out.NodeSelector = cloneStringMap(p.NodeSelector)
	if p.Affinity != nil {
		affinity := p.Affinity.Clone()
		out.Affinity = &affinity
	}
	if p.TopologySpreadConstraints != nil {
		out.TopologySpreadConstraints = cloneTopologyConstraints(p.TopologySpreadConstraints)
	}
	return out
}

// LabelSelectorOperator is the operator in a label expression.
type LabelSelectorOperator string

const (
	SelectorIn           LabelSelectorOperator = "In"
	SelectorNotIn        LabelSelectorOperator = "NotIn"
	SelectorExists       LabelSelectorOperator = "Exists"
	SelectorDoesNotExist LabelSelectorOperator = "DoesNotExist"
	SelectorGt           LabelSelectorOperator = "Gt"
	SelectorLt           LabelSelectorOperator = "Lt"
)

// LabelSelectorRequirement is one requirement in a label selector.
type LabelSelectorRequirement struct {
	Key      string
	Operator LabelSelectorOperator
	Values   []string
}

// LabelSelector is a conjunction of match labels and expressions. A zero or
// nil selector matches every label set.
type LabelSelector struct {
	MatchLabels      map[string]string
	MatchExpressions []LabelSelectorRequirement
}

// Clone returns a deep copy of the selector.
func (s LabelSelector) Clone() LabelSelector {
	out := LabelSelector{
		MatchLabels: cloneStringMap(s.MatchLabels),
	}
	if s.MatchExpressions != nil {
		out.MatchExpressions = make([]LabelSelectorRequirement, len(s.MatchExpressions))
		for i, requirement := range s.MatchExpressions {
			out.MatchExpressions[i] = requirement
			if requirement.Values != nil {
				out.MatchExpressions[i].Values = append([]string(nil), requirement.Values...)
			}
		}
	}
	return out
}

// Matches reports whether labels satisfy every selector requirement.
func (s *LabelSelector) Matches(labels map[string]string) bool {
	if s == nil {
		return true
	}
	for key, value := range s.MatchLabels {
		actual, exists := labels[key]
		if !exists || actual != value {
			return false
		}
	}
	for _, requirement := range s.MatchExpressions {
		if !matchesLabelRequirement(labels, requirement) {
			return false
		}
	}
	return true
}

// NodeSelectorRequirement is one node label requirement.
type NodeSelectorRequirement struct {
	Key      string
	Operator LabelSelectorOperator
	Values   []string
}

// NodeSelectorTerm is a conjunction of node requirements.
type NodeSelectorTerm struct {
	MatchExpressions []NodeSelectorRequirement
}

// PreferredSchedulingTerm is a weighted preferred node selector term.
type PreferredSchedulingTerm struct {
	Weight     int32
	Preference NodeSelectorTerm
}

// RequiredNodeAffinity is an OR over node selector terms.
type RequiredNodeAffinity struct {
	NodeSelectorTerms []NodeSelectorTerm
}

// NodeAffinity contains hard and soft node constraints.
type NodeAffinity struct {
	Required  *RequiredNodeAffinity
	Preferred []PreferredSchedulingTerm
}

// PodAffinityTerm describes a pod relationship in a topology domain.
// Empty Namespaces means the incoming pod's namespace.
type PodAffinityTerm struct {
	LabelSelector     *LabelSelector
	Namespaces        []string
	NamespaceSelector *LabelSelector
	TopologyKey       string
}

// WeightedPodAffinityTerm is a soft pod relationship.
type WeightedPodAffinityTerm struct {
	Weight int32
	Term   PodAffinityTerm
}

// PodAffinity contains hard and soft co-location constraints.
type PodAffinity struct {
	Required  []PodAffinityTerm
	Preferred []WeightedPodAffinityTerm
}

// PodAntiAffinity contains hard and soft separation constraints.
type PodAntiAffinity struct {
	Required  []PodAffinityTerm
	Preferred []WeightedPodAffinityTerm
}

// Affinity contains all affinity classes.
type Affinity struct {
	NodeAffinity    *NodeAffinity
	PodAffinity     *PodAffinity
	PodAntiAffinity *PodAntiAffinity
}

// Clone returns a deep copy of the affinity settings.
func (a *Affinity) Clone() Affinity {
	if a == nil {
		return Affinity{}
	}
	out := Affinity{}
	if a.NodeAffinity != nil {
		nodeAffinity := NodeAffinity{}
		if a.NodeAffinity.Required != nil {
			required := RequiredNodeAffinity{}
			if a.NodeAffinity.Required.NodeSelectorTerms != nil {
				required.NodeSelectorTerms = make([]NodeSelectorTerm, len(a.NodeAffinity.Required.NodeSelectorTerms))
				for i, term := range a.NodeAffinity.Required.NodeSelectorTerms {
					required.NodeSelectorTerms[i] = cloneNodeSelectorTerm(term)
				}
			}
			nodeAffinity.Required = &required
		}
		if a.NodeAffinity.Preferred != nil {
			nodeAffinity.Preferred = make([]PreferredSchedulingTerm, len(a.NodeAffinity.Preferred))
			for i, term := range a.NodeAffinity.Preferred {
				nodeAffinity.Preferred[i] = term
				nodeAffinity.Preferred[i].Preference = cloneNodeSelectorTerm(term.Preference)
			}
		}
		out.NodeAffinity = &nodeAffinity
	}
	if a.PodAffinity != nil {
		podAffinity := PodAffinity{}
		if a.PodAffinity.Required != nil {
			podAffinity.Required = make([]PodAffinityTerm, len(a.PodAffinity.Required))
			for i, term := range a.PodAffinity.Required {
				podAffinity.Required[i] = clonePodAffinityTerm(term)
			}
		}
		if a.PodAffinity.Preferred != nil {
			podAffinity.Preferred = make([]WeightedPodAffinityTerm, len(a.PodAffinity.Preferred))
			for i, term := range a.PodAffinity.Preferred {
				podAffinity.Preferred[i] = term
				podAffinity.Preferred[i].Term = clonePodAffinityTerm(term.Term)
			}
		}
		out.PodAffinity = &podAffinity
	}
	if a.PodAntiAffinity != nil {
		antiAffinity := PodAntiAffinity{}
		if a.PodAntiAffinity.Required != nil {
			antiAffinity.Required = make([]PodAffinityTerm, len(a.PodAntiAffinity.Required))
			for i, term := range a.PodAntiAffinity.Required {
				antiAffinity.Required[i] = clonePodAffinityTerm(term)
			}
		}
		if a.PodAntiAffinity.Preferred != nil {
			antiAffinity.Preferred = make([]WeightedPodAffinityTerm, len(a.PodAntiAffinity.Preferred))
			for i, term := range a.PodAntiAffinity.Preferred {
				antiAffinity.Preferred[i] = term
				antiAffinity.Preferred[i].Term = clonePodAffinityTerm(term.Term)
			}
		}
		out.PodAntiAffinity = &antiAffinity
	}
	return out
}

// UnsatisfiableConstraintAction controls topology spread enforcement.
type UnsatisfiableConstraintAction string

const (
	DoNotSchedule  UnsatisfiableConstraintAction = "DoNotSchedule"
	ScheduleAnyway UnsatisfiableConstraintAction = "ScheduleAnyway"
)

// TopologySpreadConstraint limits the skew of matching pods across domains.
type TopologySpreadConstraint struct {
	MaxSkew           int32
	TopologyKey       string
	WhenUnsatisfiable UnsatisfiableConstraintAction
	LabelSelector     *LabelSelector
	// MinDomains mirrors the Kubernetes field: when the number of observed
	// domains is below MinDomains, the global minimum is treated as zero.
	MinDomains int32
}

// PodDisruptionBudget protects matching pods in a namespace. An empty
// namespace is treated as all namespaces, which is useful for compact tests
// and self-contained snapshots.
type PodDisruptionBudget struct {
	Name         string
	Namespace    string
	Selector     LabelSelector
	MinAvailable int
}

// Cluster is a complete scheduler snapshot. Nodes and pods are copied by
// scheduling operations; callers may retain and reuse the original.
type Cluster struct {
	Nodes      []Node
	Pods       []Pod
	PDBs       []PodDisruptionBudget
	Namespaces map[string]map[string]string
}

// Clone returns a deep copy of the cluster.
func (c *Cluster) Clone() *Cluster {
	if c == nil {
		return &Cluster{}
	}
	out := &Cluster{}
	if c.Nodes != nil {
		out.Nodes = make([]Node, len(c.Nodes))
	}
	if c.Pods != nil {
		out.Pods = make([]Pod, len(c.Pods))
	}
	if c.PDBs != nil {
		out.PDBs = make([]PodDisruptionBudget, len(c.PDBs))
	}
	for i, node := range c.Nodes {
		out.Nodes[i] = node.Clone()
	}
	for i, pod := range c.Pods {
		out.Pods[i] = pod.Clone()
	}
	for i, budget := range c.PDBs {
		out.PDBs[i] = budget
		out.PDBs[i].Selector = budget.Selector.Clone()
	}
	if c.Namespaces != nil {
		out.Namespaces = make(map[string]map[string]string, len(c.Namespaces))
		for namespace, labels := range c.Namespaces {
			out.Namespaces[namespace] = cloneStringMap(labels)
		}
	}
	return out
}

// Placement is one pod-to-node decision.
type Placement struct {
	Pod      Pod
	NodeName string
	Score    int64
}

// PodGroup describes an atomic gang. MinMember is the minimum number of group
// members that must exist in the snapshot; every pending member supplied to the
// planner must be placeable before any binding is committed.
type PodGroup struct {
	Name      string
	MinMember int
	Pods      []Pod
}

// Gang is an alias kept for readability in callers.
type Gang = PodGroup

// GangPlacement is the result of a successful atomic gang placement.
type GangPlacement struct {
	Group      string
	Placements []Placement
	Score      int64
}

// UnschedulableError carries deterministic diagnostics for a pod that cannot
// be placed.
type UnschedulableError struct {
	Pod     string
	Reasons []string
}

func (e *UnschedulableError) Error() string {
	if len(e.Reasons) == 0 {
		return fmt.Sprintf("%s: %s", ErrUnschedulable, e.Pod)
	}
	return fmt.Sprintf("%s: %s: %s", ErrUnschedulable, e.Pod, strings.Join(e.Reasons, "; "))
}

// Unwrap makes errors.Is(err, ErrUnschedulable) work.
func (e *UnschedulableError) Unwrap() error { return ErrUnschedulable }

// GangUnschedulableError carries deterministic diagnostics for a failed gang.
type GangUnschedulableError struct {
	Group   string
	Reasons []string
}

func (e *GangUnschedulableError) Error() string {
	if len(e.Reasons) == 0 {
		return fmt.Sprintf("%s: %s", ErrGangUnschedulable, e.Group)
	}
	return fmt.Sprintf("%s: %s: %s", ErrGangUnschedulable, e.Group, strings.Join(e.Reasons, "; "))
}

// Unwrap makes errors.Is(err, ErrGangUnschedulable) work.
func (e *GangUnschedulableError) Unwrap() error { return ErrGangUnschedulable }

// PreemptionCost is the lexicographic objective used to rank victim sets.
// Lower is better in every field. PDBsAffected counts distinct budgets touched
// by at least one victim.
type PreemptionCost struct {
	PDBsAffected      int
	ProtectedVictims  int
	MaxVictimPriority int32
	VictimCount       int
}

// PreemptionPlan is a pure placement plan. Victims are sorted by namespace and
// name; placements are in gang input order for gang plans.
type PreemptionPlan struct {
	Preemptor  Pod
	Group      *PodGroup
	Victims    []Pod
	Placements []Placement
	Cost       PreemptionCost
}

// Scheduler binds a mutable cluster snapshot to an ergonomic API.
type Scheduler struct {
	Cluster *Cluster
}

// NewScheduler returns a scheduler operating on cluster. A nil cluster is
// replaced by an empty one.
func NewScheduler(cluster *Cluster) *Scheduler {
	if cluster == nil {
		cluster = &Cluster{}
	}
	return &Scheduler{Cluster: cluster}
}

func cloneStringMap(in map[string]string) map[string]string {
	if in == nil {
		return nil
	}
	out := make(map[string]string, len(in))
	for key, value := range in {
		out[key] = value
	}
	return out
}

func cloneNodeSelectorTerm(term NodeSelectorTerm) NodeSelectorTerm {
	out := NodeSelectorTerm{}
	if term.MatchExpressions != nil {
		out.MatchExpressions = make([]NodeSelectorRequirement, len(term.MatchExpressions))
		for i, requirement := range term.MatchExpressions {
			out.MatchExpressions[i] = requirement
			if requirement.Values != nil {
				out.MatchExpressions[i].Values = append([]string(nil), requirement.Values...)
			}
		}
	}
	return out
}

func clonePodAffinityTerm(term PodAffinityTerm) PodAffinityTerm {
	out := term
	if term.LabelSelector != nil {
		selector := term.LabelSelector.Clone()
		out.LabelSelector = &selector
	}
	if term.Namespaces != nil {
		out.Namespaces = append([]string(nil), term.Namespaces...)
	}
	if term.NamespaceSelector != nil {
		selector := term.NamespaceSelector.Clone()
		out.NamespaceSelector = &selector
	}
	return out
}

func cloneTopologyConstraints(in []TopologySpreadConstraint) []TopologySpreadConstraint {
	out := make([]TopologySpreadConstraint, len(in))
	for i, constraint := range in {
		out[i] = constraint
		if constraint.LabelSelector != nil {
			selector := constraint.LabelSelector.Clone()
			out[i].LabelSelector = &selector
		}
	}
	return out
}

func matchesLabelRequirement(labels map[string]string, requirement LabelSelectorRequirement) bool {
	value, exists := labels[requirement.Key]
	switch requirement.Operator {
	case SelectorIn:
		return exists && containsString(requirement.Values, value)
	case SelectorNotIn:
		return !exists || !containsString(requirement.Values, value)
	case SelectorExists:
		return exists
	case SelectorDoesNotExist:
		return !exists
	case SelectorGt, SelectorLt:
		if !exists || len(requirement.Values) != 1 {
			return false
		}
		return compareNumericStrings(value, requirement.Values[0], requirement.Operator == SelectorGt)
	default:
		return false
	}
}

func containsString(values []string, target string) bool {
	for _, value := range values {
		if value == target {
			return true
		}
	}
	return false
}

func sortedKeys[V any](values map[string]V) []string {
	keys := make([]string, 0, len(values))
	for key := range values {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	return keys
}
