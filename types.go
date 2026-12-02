package affinity

// LabelSelectorOperator is the operator of a LabelSelectorRequirement.
type LabelSelectorOperator string

const (
	// LabelSelectorOpIn requires the label key to exist with a value in Values.
	LabelSelectorOpIn LabelSelectorOperator = "In"
	// LabelSelectorOpNotIn requires the key to be absent or its value not in Values.
	LabelSelectorOpNotIn LabelSelectorOperator = "NotIn"
	// LabelSelectorOpExists requires the label key to exist.
	LabelSelectorOpExists LabelSelectorOperator = "Exists"
	// LabelSelectorOpDoesNotExist requires the label key to be absent.
	LabelSelectorOpDoesNotExist LabelSelectorOperator = "DoesNotExist"
)

// LabelSelectorRequirement is a single label selection requirement, matching
// the semantics of metav1.LabelSelectorRequirement.
type LabelSelectorRequirement struct {
	Key      string
	Operator LabelSelectorOperator
	Values   []string
}

// LabelSelector is a standard-library-only subset of metav1.LabelSelector.
// A nil selector matches every label set; a non-nil empty selector also
// matches everything.
type LabelSelector struct {
	// MatchLabels maps label keys to exact required values.
	MatchLabels map[string]string
	// MatchExpressions are AND-ed together with MatchLabels.
	MatchExpressions []LabelSelectorRequirement
}

// NewLabelSelector builds a selector from equality match labels.
func NewLabelSelector(matchLabels map[string]string) *LabelSelector {
	labels := make(map[string]string, len(matchLabels))
	for key, value := range matchLabels {
		labels[key] = value
	}
	return &LabelSelector{MatchLabels: labels}
}

// PodAffinityTerm describes one topology-scoped pod selection rule, mirroring
// corev1.PodAffinityTerm.
type PodAffinityTerm struct {
	// LabelSelector selects the peer pods the term applies to. Nil matches all.
	LabelSelector *LabelSelector
	// Namespaces is a static list of namespace names in scope.
	Namespaces []string
	// TopologyKey is the node label key that defines the topology domain.
	TopologyKey string
	// NamespaceSelector selects namespaces by their labels; combined with Namespaces.
	NamespaceSelector *LabelSelector
	// MatchLabelKeys augments the selector with key In (<owner value>)
	// requirements looked up from the rule-owning pod's labels.
	MatchLabelKeys []string
	// MismatchLabelKeys augments the selector with key NotIn (<owner value>)
	// requirements looked up from the rule-owning pod's labels.
	MismatchLabelKeys []string
}

// WeightedPodAffinityTerm pairs a preferred term with a scoring weight.
// Valid weights are 1..100, as in the Kubernetes API.
type WeightedPodAffinityTerm struct {
	// Weight is the term weight (1..100).
	Weight int
	// PodAffinityTerm is the embedded term.
	PodAffinityTerm
}

// PodAffinity groups required and preferred pod affinity rules.
type PodAffinity struct {
	// RequiredDuringSchedulingIgnoredDuringExecution are hard constraints.
	RequiredDuringSchedulingIgnoredDuringExecution []PodAffinityTerm
	// PreferredDuringSchedulingIgnoredDuringExecution are soft weighted scores.
	PreferredDuringSchedulingIgnoredDuringExecution []WeightedPodAffinityTerm
}

// PodAntiAffinity groups required and preferred pod anti-affinity rules.
type PodAntiAffinity struct {
	// RequiredDuringSchedulingIgnoredDuringExecution are hard constraints.
	RequiredDuringSchedulingIgnoredDuringExecution []PodAffinityTerm
	// PreferredDuringSchedulingIgnoredDuringExecution are soft weighted scores.
	PreferredDuringSchedulingIgnoredDuringExecution []WeightedPodAffinityTerm
}

// Affinity is the pod-affinity portion of a pod specification.
type Affinity struct {
	PodAffinity     *PodAffinity
	PodAntiAffinity *PodAntiAffinity
}

// Node is a scheduling node with its labels.
type Node struct {
	Name   string
	Labels map[string]string
}

// Namespace is a Kubernetes namespace with its labels, used by
// NamespaceSelector evaluation.
type Namespace struct {
	Name   string
	Labels map[string]string
}

// PodPhase is the lifecycle phase of a simulated pod.
type PodPhase string

const (
	// PodPhasePending means the pod is not yet bound to a node.
	PodPhasePending PodPhase = "Pending"
	// PodPhaseRunning means the pod is bound and active.
	PodPhaseRunning PodPhase = "Running"
	// PodPhaseSucceeded is a terminal phase and the pod is excluded as a peer.
	PodPhaseSucceeded PodPhase = "Succeeded"
	// PodPhaseFailed is a terminal phase and the pod is excluded as a peer.
	PodPhaseFailed PodPhase = "Failed"
)

// DefaultNamespace is used when a Pod leaves Namespace empty.
const DefaultNamespace = "default"

// Pod is the minimal pod model the scheduler reasons about.
type Pod struct {
	Name      string
	Namespace string
	Labels    map[string]string
	// Node is the name of the node the pod is bound to; empty means unscheduled.
	Node string
	// Phase defaults to active behavior when empty and Node is set.
	Phase    PodPhase
	Affinity *Affinity
}

// Key returns the namespace/name identity of the pod.
func (p *Pod) Key() string {
	if p == nil {
		return ""
	}
	ns := p.Namespace
	if ns == "" {
		ns = DefaultNamespace
	}
	return ns + "/" + p.Name
}

// Active reports whether the pod is bound to a node and not in a terminal
// phase. An empty Phase with a Node set is treated as running.
func (p *Pod) Active() bool {
	if p == nil || p.Node == "" {
		return false
	}
	return p.Phase != PodPhaseSucceeded && p.Phase != PodPhaseFailed
}

// Cluster is the scheduling universe: nodes, namespaces and the pods already
// placed. A Scheduler reads it; PlaceAll appends newly bound pods to it.
type Cluster struct {
	Nodes      []Node
	Namespaces []Namespace
	Pods       []Pod
}

// Node looks up a node by name.
func (c *Cluster) Node(name string) (Node, bool) {
	if c == nil {
		return Node{}, false
	}
	for i := range c.Nodes {
		if c.Nodes[i].Name == name {
			return c.Nodes[i], true
		}
	}
	return Node{}, false
}

// Namespace looks up a namespace by name.
func (c *Cluster) Namespace(name string) (Namespace, bool) {
	if c == nil {
		return Namespace{}, false
	}
	for i := range c.Namespaces {
		if c.Namespaces[i].Name == name {
			return c.Namespaces[i], true
		}
	}
	return Namespace{}, false
}

// AddPod appends a pod to the cluster snapshot.
func (c *Cluster) AddPod(pod Pod) {
	if c == nil {
		return
	}
	c.Pods = append(c.Pods, pod)
}
