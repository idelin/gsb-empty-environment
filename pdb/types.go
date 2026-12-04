package pdb

import "time"

// UnhealthyPodEvictionPolicy controls whether eviction of Running-but-not-Ready
// pods is exempted from the disruption budget.
type UnhealthyPodEvictionPolicy string

const (
	// IfHealthyBudget means unhealthy pods consume the disruption budget.
	// Unhealthy pods can only be evicted while the healthy budget is satisfied.
	IfHealthyBudget UnhealthyPodEvictionPolicy = "IfHealthyBudget"

	// AlwaysAllow means Running-but-not-Ready pods are always evictable even
	// when disruptionsAllowed is zero, so node drains cannot deadlock.
	AlwaysAllow UnhealthyPodEvictionPolicy = "AlwaysAllow"
)

// LabelSelectorRequirement is the stdlib-only equivalent of
// metav1.LabelSelectorRequirement.
type LabelSelectorRequirement struct {
	Key      string
	Operator string
	Values   []string
}

const (
	SelectorOpIn           = "In"
	SelectorOpNotIn        = "NotIn"
	SelectorOpExists       = "Exists"
	SelectorOpDoesNotExist = "DoesNotExist"
)

// LabelSelector matches pods by labels. A nil or zero selector matches every pod.
type LabelSelector struct {
	MatchLabels      map[string]string
	MatchExpressions []LabelSelectorRequirement
}

// PodPhase mirrors the subset of v1.PodPhase values needed by the adjudicator.
type PodPhase string

const (
	PodPending   PodPhase = "Pending"
	PodRunning   PodPhase = "Running"
	PodSucceeded PodPhase = "Succeeded"
	PodFailed    PodPhase = "Failed"
)

// OwnerReference identifies a pod's controlling object (Deployment ReplicaSet,
// StatefulSet, ...) by UID.
type OwnerReference struct {
	APIVersion string
	Kind       string
	Name       string
	UID        string
	Controller bool
}

// Pod is the minimal pod representation required for budget accounting.
type Pod struct {
	UID               string
	Name              string
	Namespace         string
	NodeName          string
	Phase             PodPhase
	Ready             bool
	Labels            map[string]string
	OwnerReferences   []OwnerReference
	DeletionTimestamp time.Time
	// ResourceVersion is the optimistic-concurrency version of the pod object.
	ResourceVersion string
}

// IsTerminal reports whether the pod can no longer hold a budget slot.
func (p *Pod) IsTerminal() bool {
	return p.Phase == PodSucceeded || p.Phase == PodFailed
}

// IsDeleting reports whether an eviction/delete request is already in flight at
// the API level.
func (p *Pod) IsDeleting() bool {
	return !p.DeletionTimestamp.IsZero()
}

// PodDisruptionBudgetSpec describes a PDB object. MinAvailable takes precedence
// over MaxUnavailable when both are set, matching upstream validation. When
// neither is set the controller default of maxUnavailable=1% applies.
type PodDisruptionBudgetSpec struct {
	Name      string
	Namespace string
	// UID is used to distinguish PDB objects in the overlapping-PDB check.
	UID string

	Selector LabelSelector

	MinAvailable    *IntOrString
	MaxUnavailable  *IntOrString
	UnhealthyPolicy UnhealthyPodEvictionPolicy
	ResourceVersion string
}

// EvictionRequest is an eviction subresource request targeting a single pod.
type EvictionRequest struct {
	PodName   string
	Namespace string
	// PodResourceVersion, when non-empty, is an optimistic precondition: the
	// eviction only succeeds if the live pod still has this version.
	PodResourceVersion string
}

// Decision is the outcome of a successful eviction adjudication.
type Decision struct {
	// Allowed indicates that the eviction may proceed against the API server.
	Allowed bool
	// PodUID identifies the pod whose eviction was admitted.
	PodUID string
	// PDBName is empty when no PDB protects the pod.
	PDBName string
	// Exempt indicates an unhealthy-pod eviction admitted under AlwaysAllow
	// without consuming a disruption-budget slot.
	Exempt bool
	// Idempotent indicates the pod was already tracked as disrupted, so this
	// request duplicated an earlier admitted eviction and did not deduct again.
	Idempotent bool
}

// PDBStatus is the observed budget state, equivalent to
// policy/v1 PodDisruptionBudgetStatus.
type PDBStatus struct {
	ObservedGeneration int64
	DisruptedPods      map[string]time.Time
	DisruptionsAllowed int
	CurrentHealthy     int
	DesiredHealthy     int
	ExpectedPods       int
	ResourceVersion    string
}

// ControllerScale reports the desired replica count of a pod's controller.
type ControllerScale struct {
	// Replicas is the controller's spec.replicas, or the observed scale for
	// controllers that do not expose a scale subresource.
	Replicas int
}

// ScaleResolver looks up controller scale by the controller owner of a pod.
type ScaleResolver interface {
	ResolveScale(owner OwnerReference) (ControllerScale, error)
}

// Clock abstracts time so the 2-minute disrupted-pod expiry is testable.
type Clock interface {
	Now() time.Time
}

type realClock struct{}

func (realClock) Now() time.Time { return time.Now() }

// MaxDisruptedPodAge mirrors upstream disruptionController's
// stalePodEvictionTimeout: an eviction record older than two minutes is
// considered lost and reclaimed so the budget can never deadlock.
const MaxDisruptedPodAge = 2 * time.Minute
