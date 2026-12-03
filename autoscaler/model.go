package autoscaler

import (
	"fmt"
	"sort"
	"strings"
	"time"
)

// TaintEffect controls how a taint affects scheduling.
type TaintEffect string

const (
	TaintNoSchedule       TaintEffect = "NoSchedule"
	TaintPreferNoSchedule TaintEffect = "PreferNoSchedule"
	TaintNoExecute        TaintEffect = "NoExecute"
)

// Taint is a node taint.
type Taint struct {
	Key    string
	Value  string
	Effect TaintEffect
}

// Toleration allows a pod to be scheduled onto a tainted node.
type Toleration struct {
	Key               string
	Operator          string // Equal (default) or Exists
	Value             string
	Effect            TaintEffect // empty matches every effect
	TolerationSeconds int64
}

// PodPhase mirrors the lifecycle phases relevant to autoscaling.
type PodPhase string

const (
	PodPending   PodPhase = "Pending"
	PodRunning   PodPhase = "Running"
	PodSucceeded PodPhase = "Succeeded"
	PodFailed    PodPhase = "Failed"
)

// Node is a schedulable cluster node. A zero-valued Ready field is treated
// as ready for convenient snapshots; set NotReady, Unschedulable, or Cordoned
// to make a node unusable.
type Node struct {
	Name          string
	NodeGroup     string
	Allocatable   Resources
	Capacity      Resources // fallback when Allocatable is unset
	Labels        map[string]string
	Zone          string
	Taints        []Taint
	Ready         bool
	NotReady      bool
	Unschedulable bool // cordoned
	Cordoned      bool
	MaxPods       int
	Pods          []Pod
}

// NodeTemplate describes the nodes a NodeGroup would create.
type NodeTemplate struct {
	Allocatable Resources
	Capacity    Resources
	Labels      map[string]string
	Taints      []Taint
	Zone        string
	MaxPods     int
}

// NodeGroup is a homogeneous pool of machines.
type NodeGroup struct {
	Name         string
	MinSize      int
	MaxSize      int
	Template     NodeTemplate
	PricePerNode float64
	Price        float64 // fallback for PricePerNode
	Labels       map[string]string
	Taints       []Taint
	Zones        []string
	Unlimited    bool
}

// EffectivePrice returns the configured per-node price.
func (g NodeGroup) EffectivePrice() float64 {
	if g.PricePerNode != 0 {
		return g.PricePerNode
	}
	return g.Price
}

// TemplateResources returns the template allocatable resources.
func (g NodeGroup) TemplateResources() Resources {
	r := g.Template.Allocatable
	if r.IsZero() {
		r = g.Template.Capacity
	}
	return r
}

func nodeResources(n Node) Resources {
	r := n.Allocatable
	if r.IsZero() {
		r = n.Capacity
	}
	return r
}

// Controller kinds used by the package. DaemonSet and mirror pods are
// deliberately treated differently from workload controllers.
const (
	ControllerDaemonSet   = "DaemonSet"
	ControllerReplicaSet  = "ReplicaSet"
	ControllerStatefulSet = "StatefulSet"
)

// Pod is the scheduling view of a workload replica.
type Pod struct {
	Name      string
	Namespace string
	UID       string
	Phase     PodPhase
	NodeName  string

	Requests Resources
	Usage    *Resources // optional observed usage; Requests is used when nil
	Labels   map[string]string

	NodeSelector       map[string]string
	Tolerations        []Toleration
	Affinity           *Affinity
	NodeAffinity       *NodeAffinity
	PodAffinity        []PodAffinityTerm
	PodAntiAffinity    []PodAffinityTerm
	TopologySpread     []TopologySpreadConstraint
	VolumeNodeAffinity *NodeAffinity
	VolumeZones        []string

	// Controller indicates the owner kind (ReplicaSet, StatefulSet, Job,
	// DaemonSet, ...). ControllerOwner is a convenience alias. A scheduled
	// pod with neither set is treated as an orphan and blocks scale-down.
	Controller      string
	ControllerOwner string
	OwnerKind       string

	DaemonSet   bool
	IsDaemonSet bool
	MirrorPod   bool
	IsMirrorPod bool

	LocalStorage     bool
	UsesLocalStorage bool

	UnschedulableReasons []string
	SchedulingBlockers   []string
	Priority             int32
}

// EffectivePhase returns the phase, inferring pending/running from NodeName
// when the phase was left empty.
func (p Pod) EffectivePhase() PodPhase {
	if p.Phase != "" {
		return p.Phase
	}
	if p.NodeName != "" {
		return PodRunning
	}
	return PodPending
}

func (p Pod) controllerKind() string {
	for _, value := range []string{p.Controller, p.ControllerOwner, p.OwnerKind} {
		if strings.TrimSpace(value) != "" {
			return value
		}
	}
	return ""
}

// DaemonSetPod reports whether the pod is owned by a DaemonSet.
func (p Pod) DaemonSetPod() bool {
	return p.DaemonSet || p.IsDaemonSet || strings.EqualFold(strings.TrimSpace(p.controllerKind()), ControllerDaemonSet)
}

// MirrorPodPod reports whether the pod is a static/mirror pod.
func (p Pod) MirrorPodPod() bool {
	return p.MirrorPod || p.IsMirrorPod
}

// HasLocalStorage reports whether the pod depends on node-local storage.
func (p Pod) HasLocalStorage() bool {
	return p.LocalStorage || p.UsesLocalStorage
}

// HasController reports whether a regular workload controller owns the pod.
func (p Pod) HasController() bool {
	kind := strings.ToLower(strings.TrimSpace(p.controllerKind()))
	return kind != "" && kind != strings.ToLower(ControllerDaemonSet)
}

// Orphan reports whether a scheduled, non-DaemonSet, non-mirror pod has no
// controller. Such pods cannot be recreated and must not be evicted by scale
// down.
func (p Pod) Orphan() bool {
	return p.EffectivePhase() != PodPending && !p.DaemonSetPod() && !p.MirrorPodPod() && !p.HasController()
}

// EffectiveUsage returns observed usage when present, otherwise requests.
func (p Pod) EffectiveUsage() Resources {
	if p.Usage != nil {
		return *p.Usage
	}
	return p.Requests
}

// Affinity groups the pod affinity rules.
type Affinity struct {
	NodeAffinity    *NodeAffinity
	PodAffinity     []PodAffinityTerm
	PodAntiAffinity []PodAffinityTerm
}

// NodeAffinity is a set of required node selector terms.
type NodeAffinity struct {
	Required  []NodeSelectorTerm
	Preferred []PreferredSchedulingTerm
}

// PreferredSchedulingTerm is accepted for model completeness but only
// required terms participate in feasibility decisions.
type PreferredSchedulingTerm struct {
	Weight     int32
	Preference NodeSelectorTerm
}

// NodeSelectorTerm is a conjunction of requirements.
type NodeSelectorTerm struct {
	MatchExpressions []NodeSelectorRequirement
}

// NodeSelectorRequirement is one label expression.
type NodeSelectorRequirement struct {
	Key      string
	Operator string // In, NotIn, Exists, DoesNotExist, Gt, Lt
	Values   []string
}

// LabelSelector selects pods.
type LabelSelector struct {
	MatchLabels      map[string]string
	MatchExpressions []NodeSelectorRequirement
}

// PodAffinityTerm requires or forbids co-location with matching pods.
type PodAffinityTerm struct {
	LabelSelector LabelSelector
	Namespaces    []string
	TopologyKey   string
}

// TopologySpreadConstraint constrains the distribution of matching pods.
type TopologySpreadConstraint struct {
	MaxSkew           int32
	TopologyKey       string
	WhenUnsatisfiable string // DoNotSchedule or ScheduleAnyway
	LabelSelector     LabelSelector
	MinDomains        int32
}

// PodDisruptionBudget describes how many selected pods may be disrupted.
type PodDisruptionBudget struct {
	Name           string
	Namespace      string
	MinAvailable   int32
	MaxUnavailable int32
	Selector       LabelSelector
}

// Cluster is the complete planning snapshot.
type Cluster struct {
	Nodes           []Node
	Pods            []Pod // scheduled pods may use Pod.NodeName
	PendingPods     []Pod
	NodeGroups      []NodeGroup
	PDBs            []PodDisruptionBudget
	LastScaleUpAt   time.Time
	LastScaleDownAt time.Time
	Now             time.Time
}

// clusterView is a normalized snapshot used internally by the planners.
type clusterView struct {
	Nodes           []Node
	Pending         []Pod
	Groups          []NodeGroup
	PDBs            []PodDisruptionBudget
	LastScaleUpAt   time.Time
	LastScaleDownAt time.Time
	Now             time.Time
}

func podKey(p Pod) string {
	if p.UID != "" {
		return p.UID
	}
	if p.Namespace != "" || p.Name != "" {
		return p.Namespace + "/" + p.Name
	}
	return fmt.Sprintf("pod-%p", &p)
}

func normalizeCluster(c Cluster) clusterView {
	v := clusterView{
		Nodes:           append([]Node(nil), c.Nodes...),
		Groups:          append([]NodeGroup(nil), c.NodeGroups...),
		PDBs:            append([]PodDisruptionBudget(nil), c.PDBs...),
		Pending:         append([]Pod(nil), c.PendingPods...),
		LastScaleUpAt:   c.LastScaleUpAt,
		LastScaleDownAt: c.LastScaleDownAt,
		Now:             c.Now,
	}
	for i := range v.Nodes {
		v.Nodes[i].Pods = append([]Pod(nil), v.Nodes[i].Pods...)
		if v.Nodes[i].Labels == nil {
			v.Nodes[i].Labels = make(map[string]string)
		}
		if v.Nodes[i].Name != "" {
			if _, ok := v.Nodes[i].Labels["kubernetes.io/hostname"]; !ok {
				v.Nodes[i].Labels["kubernetes.io/hostname"] = v.Nodes[i].Name
			}
			if _, ok := v.Nodes[i].Labels["topology.kubernetes.io/hostname"]; !ok {
				v.Nodes[i].Labels["topology.kubernetes.io/hostname"] = v.Nodes[i].Name
			}
		}
		zone := v.Nodes[i].Zone
		if zone == "" {
			zone = nodeZone(v.Nodes[i].Labels)
		}
		if zone != "" {
			if _, ok := v.Nodes[i].Labels["topology.kubernetes.io/zone"]; !ok {
				v.Nodes[i].Labels["topology.kubernetes.io/zone"] = zone
			}
			if _, ok := v.Nodes[i].Labels["failure-domain.beta.kubernetes.io/zone"]; !ok {
				v.Nodes[i].Labels["failure-domain.beta.kubernetes.io/zone"] = zone
			}
		}
		for j := range v.Nodes[i].Pods {
			if v.Nodes[i].Pods[j].NodeName == "" {
				v.Nodes[i].Pods[j].NodeName = v.Nodes[i].Name
			}
			if v.Nodes[i].Pods[j].Phase == "" {
				v.Nodes[i].Pods[j].Phase = PodRunning
			}
		}
	}
	seen := map[string]bool{}
	for i := range v.Nodes {
		for j := range v.Nodes[i].Pods {
			seen[podKey(v.Nodes[i].Pods[j])] = true
		}
	}
	// Attach scheduled pods supplied at the top level.
	for i := range c.Pods {
		p := c.Pods[i]
		if p.EffectivePhase() == PodPending {
			if !seen[podKey(p)] {
				seen[podKey(p)] = true
				v.Pending = append(v.Pending, p)
			}
			continue
		}
		if p.NodeName == "" {
			continue
		}
		if seen[podKey(p)] {
			continue
		}
		for j := range v.Nodes {
			if v.Nodes[j].Name == p.NodeName {
				v.Nodes[j].Pods = append(v.Nodes[j].Pods, p)
				seen[podKey(p)] = true
				break
			}
		}
	}
	for i := range c.PendingPods {
		p := c.PendingPods[i]
		if !seen[podKey(p)] {
			seen[podKey(p)] = true
			v.Pending = append(v.Pending, p)
		}
	}
	return v
}

func nodeGroupName(n Node) string {
	if n.NodeGroup != "" {
		return n.NodeGroup
	}
	for _, key := range []string{
		"cluster-autoscaler/node-group",
		"cloud.google.com/gke-nodepool",
		"eks.amazonaws.com/nodegroup",
		"karpenter.sh/nodepool",
	} {
		if value := n.Labels[key]; value != "" {
			return value
		}
	}
	return ""
}

func nodeGroupCount(nodes []Node, group NodeGroup) int {
	count := 0
	for _, n := range nodes {
		if nodeGroupName(n) == group.Name {
			count++
		}
	}
	return count
}

func mergedLabels(base, extra map[string]string) map[string]string {
	out := make(map[string]string, len(base)+len(extra))
	for k, v := range base {
		out[k] = v
	}
	for k, v := range extra {
		out[k] = v
	}
	return out
}

func mergedTaints(base, extra []Taint) []Taint {
	out := append([]Taint(nil), base...)
	out = append(out, extra...)
	return out
}

func sortedKeys(m map[string]string) []string {
	keys := make([]string, 0, len(m))
	for k := range m {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	return keys
}
