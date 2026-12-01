// Package scheduler implements a deterministic, dependency-free scheduling
// framework for container orchestration control planes.
//
// The package evaluates immutable cluster snapshots. Scheduling, scoring and
// preemption never mutate a caller-owned Snapshot; mutations are performed in
// copy-on-write transactions and are committed to a new Snapshot.
package scheduler

import (
	"fmt"
	"sort"
	"strconv"
	"strings"
)

// ResourceName identifies an extended resource. CPU is measured in
// millicores, memory in bytes, and all other resources are integer counts.
type ResourceName string

const (
	ResourceCPU    ResourceName = "cpu"
	ResourceMemory ResourceName = "memory"
	ResourceGPU    ResourceName = "nvidia.com/gpu"
)

// Resources is an immutable-by-convention resource vector. Call Add or Sub to
// obtain a new vector instead of mutating a vector owned by another component.
type Resources map[ResourceName]int64

// NewResources returns an empty resource vector.
func NewResources() Resources {
	return make(Resources)
}

// Clone returns an independent copy of r.
func (r Resources) Clone() Resources {
	if r == nil {
		return nil
	}
	out := make(Resources, len(r))
	for name, value := range r {
		out[name] = value
	}
	return out
}

// Get returns the amount of name. Missing resources are zero.
func (r Resources) Get(name ResourceName) int64 {
	return r[name]
}

// Add returns r + other.
func (r Resources) Add(other Resources) Resources {
	out := r.Clone()
	if out == nil {
		out = make(Resources, len(other))
	}
	for name, value := range other {
		out[name] += value
	}
	return out
}

// Sub returns r - other. The result may contain negative values so callers can
// use it for accounting; resource requests themselves must not be negative.
func (r Resources) Sub(other Resources) Resources {
	out := r.Clone()
	if out == nil {
		out = make(Resources, len(other))
	}
	for name, value := range other {
		out[name] -= value
	}
	return out
}

// Fits reports whether r is less than or equal to capacity for every resource.
func (r Resources) Fits(capacity Resources) bool {
	for name, needed := range r {
		if needed <= 0 {
			continue
		}
		if needed > capacity[name] {
			return false
		}
	}
	return true
}

// IsZero reports whether every resource amount is zero.
func (r Resources) IsZero() bool {
	for _, value := range r {
		if value != 0 {
			return false
		}
	}
	return true
}

// Total returns a deterministic sum. It is useful for compact tie-breaking.
func (r Resources) Total() int64 {
	var total int64
	for _, value := range r {
		total += value
	}
	return total
}

// Equal reports exact vector equality, including missing versus zero entries.
func (r Resources) Equal(other Resources) bool {
	if len(r) != len(other) {
		return false
	}
	for name, value := range r {
		if other[name] != value {
			return false
		}
	}
	return true
}

// String returns a stable representation suitable for logs and test output.
func (r Resources) String() string {
	names := make([]string, 0, len(r))
	for name := range r {
		names = append(names, string(name))
	}
	sort.Strings(names)
	parts := make([]string, 0, len(names))
	for _, name := range names {
		parts = append(parts, fmt.Sprintf("%s=%d", name, r[ResourceName(name)]))
	}
	return "{" + strings.Join(parts, ",") + "}"
}

// Labels is a set of key/value metadata.
type Labels map[string]string

// Clone returns an independent copy of l.
func (l Labels) Clone() Labels {
	if l == nil {
		return nil
	}
	out := make(Labels, len(l))
	for key, value := range l {
		out[key] = value
	}
	return out
}

// LabelSelectorOperator is an operator in a label selector expression.
type LabelSelectorOperator string

const (
	LabelSelectorIn           LabelSelectorOperator = "In"
	LabelSelectorNotIn        LabelSelectorOperator = "NotIn"
	LabelSelectorExists       LabelSelectorOperator = "Exists"
	LabelSelectorDoesNotExist LabelSelectorOperator = "DoesNotExist"
)

// LabelSelectorRequirement is a single label selector expression.
type LabelSelectorRequirement struct {
	Key      string
	Operator LabelSelectorOperator
	Values   []string
}

// LabelSelector selects objects by labels. An empty selector matches every
// object.
type LabelSelector struct {
	MatchLabels      Labels
	MatchExpressions []LabelSelectorRequirement
}

// Clone returns an independent copy of s.
func (s LabelSelector) Clone() LabelSelector {
	out := LabelSelector{MatchLabels: s.MatchLabels.Clone()}
	if s.MatchExpressions != nil {
		out.MatchExpressions = make([]LabelSelectorRequirement, len(s.MatchExpressions))
		for i, expr := range s.MatchExpressions {
			out.MatchExpressions[i] = expr
			out.MatchExpressions[i].Values = append([]string(nil), expr.Values...)
		}
	}
	return out
}

// Empty reports whether the selector has no requirements.
func (s LabelSelector) Empty() bool {
	return len(s.MatchLabels) == 0 && len(s.MatchExpressions) == 0
}

// Matches reports whether labels satisfy every selector requirement.
func (s LabelSelector) Matches(labels Labels) bool {
	for key, want := range s.MatchLabels {
		if got, ok := labels[key]; !ok || got != want {
			return false
		}
	}
	for _, expr := range s.MatchExpressions {
		got, exists := labels[expr.Key]
		switch expr.Operator {
		case LabelSelectorIn:
			if !exists || !containsString(expr.Values, got) {
				return false
			}
		case LabelSelectorNotIn:
			if exists && containsString(expr.Values, got) {
				return false
			}
		case LabelSelectorExists:
			if !exists {
				return false
			}
		case LabelSelectorDoesNotExist:
			if exists {
				return false
			}
		default:
			return false
		}
	}
	return true
}

func containsString(values []string, value string) bool {
	for _, item := range values {
		if item == value {
			return true
		}
	}
	return false
}

// NodeSelectorOperator is an operator in a node selector expression.
type NodeSelectorOperator string

const (
	NodeSelectorIn           NodeSelectorOperator = "In"
	NodeSelectorNotIn        NodeSelectorOperator = "NotIn"
	NodeSelectorExists       NodeSelectorOperator = "Exists"
	NodeSelectorDoesNotExist NodeSelectorOperator = "DoesNotExist"
	NodeSelectorGt           NodeSelectorOperator = "Gt"
	NodeSelectorLt           NodeSelectorOperator = "Lt"
)

// NodeSelectorRequirement is a single node label expression.
type NodeSelectorRequirement struct {
	Key      string
	Operator NodeSelectorOperator
	Values   []string
}

// NodeSelectorTerm is a disjunction of requirements (all must match).
type NodeSelectorTerm struct {
	MatchExpressions []NodeSelectorRequirement
}

// Matches reports whether node labels satisfy all requirements in the term.
func (t NodeSelectorTerm) Matches(labels Labels) bool {
	for _, expr := range t.MatchExpressions {
		value, exists := labels[expr.Key]
		switch expr.Operator {
		case NodeSelectorIn:
			if !exists || !containsString(expr.Values, value) {
				return false
			}
		case NodeSelectorNotIn:
			if exists && containsString(expr.Values, value) {
				return false
			}
		case NodeSelectorExists:
			if !exists {
				return false
			}
		case NodeSelectorDoesNotExist:
			if exists {
				return false
			}
		case NodeSelectorGt, NodeSelectorLt:
			if !exists || len(expr.Values) != 1 {
				return false
			}
			left, errLeft := strconv.ParseInt(value, 10, 64)
			right, errRight := strconv.ParseInt(expr.Values[0], 10, 64)
			if errLeft != nil || errRight != nil {
				return false
			}
			if expr.Operator == NodeSelectorGt && left <= right {
				return false
			}
			if expr.Operator == NodeSelectorLt && left >= right {
				return false
			}
		default:
			return false
		}
	}
	return true
}

// WeightedNodeSelectorTerm associates a preference with a node selector term.
type WeightedNodeSelectorTerm struct {
	Weight int
	Term   NodeSelectorTerm
}

// NodeAffinity contains required and preferred node label constraints.
// Required terms are ORed; preferred terms contribute to the node score.
type NodeAffinity struct {
	Required  []NodeSelectorTerm
	Preferred []WeightedNodeSelectorTerm
}

// Clone returns an independent copy of a.
func (a NodeAffinity) Clone() NodeAffinity {
	out := NodeAffinity{}
	if a.Required != nil {
		out.Required = make([]NodeSelectorTerm, len(a.Required))
		for i, term := range a.Required {
			out.Required[i] = term.Clone()
		}
	}
	if a.Preferred != nil {
		out.Preferred = make([]WeightedNodeSelectorTerm, len(a.Preferred))
		for i, weighted := range a.Preferred {
			out.Preferred[i] = WeightedNodeSelectorTerm{Weight: weighted.Weight, Term: weighted.Term.Clone()}
		}
	}
	return out
}

// Clone returns an independent copy of t.
func (t NodeSelectorTerm) Clone() NodeSelectorTerm {
	out := NodeSelectorTerm{}
	if t.MatchExpressions != nil {
		out.MatchExpressions = make([]NodeSelectorRequirement, len(t.MatchExpressions))
		for i, expr := range t.MatchExpressions {
			out.MatchExpressions[i] = expr
			out.MatchExpressions[i].Values = append([]string(nil), expr.Values...)
		}
	}
	return out
}

// TaintEffect controls when a taint repels pods.
type TaintEffect string

const (
	TaintEffectNoSchedule       TaintEffect = "NoSchedule"
	TaintEffectPreferNoSchedule TaintEffect = "PreferNoSchedule"
	TaintEffectNoExecute        TaintEffect = "NoExecute"
)

// Taint is a node property that repels pods unless tolerated.
type Taint struct {
	Key    string
	Value  string
	Effect TaintEffect
}

// TolerationOperator is the matching operator of a toleration.
type TolerationOperator string

const (
	TolerationOpEqual  TolerationOperator = "Equal"
	TolerationOpExists TolerationOperator = "Exists"
)

// Toleration allows a pod to be placed on a node carrying a matching taint.
// An empty Effect matches every taint effect.
type Toleration struct {
	Key      string
	Operator TolerationOperator
	Value    string
	Effect   TaintEffect
}

// Tolerates reports whether t tolerates taint.
func (t Toleration) Tolerates(taint Taint) bool {
	if t.Effect != "" && t.Effect != taint.Effect {
		return false
	}
	switch t.Operator {
	case TolerationOpExists:
		return t.Key == "" || t.Key == taint.Key
	case TolerationOpEqual, "":
		return t.Key == taint.Key && t.Value == taint.Value
	default:
		return false
	}
}

// PodAffinityTerm describes a pod selector and the topology domain used to
// evaluate it. If neither Namespaces nor NamespaceSelector is set, the term is
// scoped to the owner pod's namespace.
type PodAffinityTerm struct {
	LabelSelector     LabelSelector
	TopologyKey       string
	Namespaces        []string
	NamespaceSelector *LabelSelector
}

// Clone returns an independent copy of t.
func (t PodAffinityTerm) Clone() PodAffinityTerm {
	out := t
	out.LabelSelector = t.LabelSelector.Clone()
	out.Namespaces = append([]string(nil), t.Namespaces...)
	if t.NamespaceSelector != nil {
		selector := t.NamespaceSelector.Clone()
		out.NamespaceSelector = &selector
	}
	return out
}

// WeightedPodAffinityTerm associates a preference weight with an affinity term.
type WeightedPodAffinityTerm struct {
	Weight int
	Term   PodAffinityTerm
}

// PodAffinity groups required and preferred co-location terms.
type PodAffinity struct {
	Required  []PodAffinityTerm
	Preferred []WeightedPodAffinityTerm
}

// Clone returns an independent copy of a.
func (a PodAffinity) Clone() PodAffinity {
	out := PodAffinity{}
	if a.Required != nil {
		out.Required = make([]PodAffinityTerm, len(a.Required))
		for i, term := range a.Required {
			out.Required[i] = term.Clone()
		}
	}
	if a.Preferred != nil {
		out.Preferred = make([]WeightedPodAffinityTerm, len(a.Preferred))
		for i, weighted := range a.Preferred {
			out.Preferred[i] = WeightedPodAffinityTerm{Weight: weighted.Weight, Term: weighted.Term.Clone()}
		}
	}
	return out
}

// PodAntiAffinity groups required and preferred separation terms.
type PodAntiAffinity struct {
	Required  []PodAffinityTerm
	Preferred []WeightedPodAffinityTerm
}

// Clone returns an independent copy of a.
func (a PodAntiAffinity) Clone() PodAntiAffinity {
	out := PodAntiAffinity{}
	if a.Required != nil {
		out.Required = make([]PodAffinityTerm, len(a.Required))
		for i, term := range a.Required {
			out.Required[i] = term.Clone()
		}
	}
	if a.Preferred != nil {
		out.Preferred = make([]WeightedPodAffinityTerm, len(a.Preferred))
		for i, weighted := range a.Preferred {
			out.Preferred[i] = WeightedPodAffinityTerm{Weight: weighted.Weight, Term: weighted.Term.Clone()}
		}
	}
	return out
}

// Affinity groups the pod and node affinity rules of a pod.
type Affinity struct {
	PodAffinity     *PodAffinity
	PodAntiAffinity *PodAntiAffinity
	NodeAffinity    *NodeAffinity
}

// Clone returns an independent copy of a.
func (a *Affinity) Clone() *Affinity {
	if a == nil {
		return nil
	}
	out := &Affinity{}
	if a.PodAffinity != nil {
		value := a.PodAffinity.Clone()
		out.PodAffinity = &value
	}
	if a.PodAntiAffinity != nil {
		value := a.PodAntiAffinity.Clone()
		out.PodAntiAffinity = &value
	}
	if a.NodeAffinity != nil {
		value := a.NodeAffinity.Clone()
		out.NodeAffinity = &value
	}
	return out
}

// UnsatisfiableConstraintAction controls whether a topology spread constraint
// is mandatory.
type UnsatisfiableConstraintAction string

const (
	DoNotSchedule  UnsatisfiableConstraintAction = "DoNotSchedule"
	ScheduleAnyway UnsatisfiableConstraintAction = "ScheduleAnyway"
)

// TopologySpreadConstraint limits the skew of matching pods across topology
// domains. MinDomains defaults to one.
type TopologySpreadConstraint struct {
	MaxSkew           int
	TopologyKey       string
	WhenUnsatisfiable UnsatisfiableConstraintAction
	MinDomains        int
	LabelSelector     LabelSelector
}

// Clone returns an independent copy of c.
func (c TopologySpreadConstraint) Clone() TopologySpreadConstraint {
	out := c
	out.LabelSelector = c.LabelSelector.Clone()
	return out
}

// Node is an immutable-by-convention node snapshot.
type Node struct {
	Name          string
	Labels        Labels
	Taints        []Taint
	Allocatable   Resources
	Unschedulable bool
}

// Clone returns an independent copy of n.
func (n *Node) Clone() *Node {
	if n == nil {
		return nil
	}
	return &Node{
		Name:          n.Name,
		Labels:        n.Labels.Clone(),
		Taints:        append([]Taint(nil), n.Taints...),
		Allocatable:   n.Allocatable.Clone(),
		Unschedulable: n.Unschedulable,
	}
}

// Pod is an immutable-by-convention pod snapshot.
type Pod struct {
	UID                       string
	Name                      string
	Namespace                 string
	Labels                    Labels
	Priority                  int32
	NodeName                  string
	Requests                  Resources
	Tolerations               []Toleration
	NodeSelector              Labels
	Affinity                  *Affinity
	TopologySpreadConstraints []TopologySpreadConstraint
}

// Key returns the stable identity used by snapshot indexes and transactions.
func (p *Pod) Key() string {
	if p == nil {
		return ""
	}
	if p.UID != "" {
		return "uid:" + p.UID
	}
	if p.Namespace != "" {
		return p.Namespace + "/" + p.Name
	}
	return p.Name
}

// Clone returns an independent copy of p.
func (p *Pod) Clone() *Pod {
	if p == nil {
		return nil
	}
	out := &Pod{
		UID:          p.UID,
		Name:         p.Name,
		Namespace:    p.Namespace,
		Labels:       p.Labels.Clone(),
		Priority:     p.Priority,
		NodeName:     p.NodeName,
		Requests:     p.Requests.Clone(),
		NodeSelector: p.NodeSelector.Clone(),
		Affinity:     p.Affinity.Clone(),
	}
	out.Tolerations = append([]Toleration(nil), p.Tolerations...)
	if p.TopologySpreadConstraints != nil {
		out.TopologySpreadConstraints = make([]TopologySpreadConstraint, len(p.TopologySpreadConstraints))
		for i, constraint := range p.TopologySpreadConstraints {
			out.TopologySpreadConstraints[i] = constraint.Clone()
		}
	}
	return out
}

// ToleratesTaint reports whether the pod has a toleration for taint.
func (p *Pod) ToleratesTaint(taint Taint) bool {
	for _, toleration := range p.Tolerations {
		if toleration.Tolerates(taint) {
			return true
		}
	}
	return false
}

// PodDisruptionBudget protects matching pods from voluntary disruption.
// MinAvailablePercent uses the current matching pod count as its base; when
// both fields are set the stricter requirement wins.
type PodDisruptionBudget struct {
	Name                string
	Namespace           string
	Selector            LabelSelector
	MinAvailable        int
	MinAvailablePercent int
}

// PDB is a short alias for PodDisruptionBudget.
type PDB = PodDisruptionBudget

// Clone returns an independent copy of p.
func (p PodDisruptionBudget) Clone() PodDisruptionBudget {
	out := p
	out.Selector = p.Selector.Clone()
	return out
}

// RequiredAvailable returns the minimum number of available pods required by
// the budget for a set of total matching pods.
func (p PodDisruptionBudget) RequiredAvailable(total int) int {
	required := p.MinAvailable
	if p.MinAvailablePercent > 0 {
		percentRequired := (total*p.MinAvailablePercent + 99) / 100
		if percentRequired > required {
			required = percentRequired
		}
	}
	if required < 0 {
		return 0
	}
	return required
}

// NodeScore is the deterministic score of one node for one pod.
type NodeScore struct {
	Node    string
	Score   int64
	Plugins []PluginScore
}

// PluginScore records a raw plugin score and its weighted contribution before
// division by the total configured weight.
type PluginScore struct {
	Name     string
	Weight   int
	Raw      int64
	Weighted int64
}
