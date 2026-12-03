package resize

import "time"

// ResizePolicy selects how a container's resource change is applied. This is
// the node-local counterpart of the per-container resize policy in the
// Kubernetes PodResize API.
type ResizePolicy string

const (
	// PolicyNotRequired applies the new resources in place via cgroup updates
	// without restarting the container.
	PolicyNotRequired ResizePolicy = "NotRequired"
	// PolicyRestartContainer applies the new resources through a controlled
	// container restart (the runtime re-creates the cgroup with the new spec).
	PolicyRestartContainer ResizePolicy = "RestartContainer"
)

// Valid reports whether the policy is one of the supported values. An empty
// policy is normalized to PolicyNotRequired.
func (p ResizePolicy) Valid() bool {
	return p == "" || p == PolicyNotRequired || p == PolicyRestartContainer
}

// ResizePhase is the Status.Resize state machine phase for one pod resize
// attempt. The first four mirror the Kubernetes PodResize status values;
// Completed and RolledBack are coordinator-side terminal bookkeeping states
// used so callers can observe the committed or reverted view.
type ResizePhase string

const (
	// PhaseProposed: the desired spec was accepted and a plan was built.
	PhaseProposed ResizePhase = "Proposed"
	// PhaseInProgress: admission passed and runtime updates/restarts are running.
	PhaseInProgress ResizePhase = "InProgress"
	// PhaseDeferred: node capacity is insufficient; the attempt waits in the
	// priority queue for a resource release wake-up.
	PhaseDeferred ResizePhase = "Deferred"
	// PhaseInfeasible: a hard, non-retryable rejection (immutable field drift,
	// QoS class change, invalid spec).
	PhaseInfeasible ResizePhase = "Infeasible"
	// PhaseCompleted: every container change was applied and the allocated view
	// was committed atomically.
	PhaseCompleted ResizePhase = "Completed"
	// PhaseRolledBack: an execution or safety precheck failed and all applied
	// actions were compensated; the coordinator view is back to the previous
	// committed allocation.
	PhaseRolledBack ResizePhase = "RolledBack"
)

// Terminal reports whether the phase is a final state for an attempt.
func (p ResizePhase) Terminal() bool {
	switch p {
	case PhaseInfeasible, PhaseCompleted, PhaseRolledBack:
		return true
	default:
		return false
	}
}

// Reason is a machine-readable reason code attached to a resize status/error.
type Reason string

const (
	ReasonNone              Reason = ""
	ReasonImmutableField    Reason = "ImmutableFieldModified"
	ReasonQoSChanged        Reason = "QoSClassChanged"
	ReasonInvalidSpec       Reason = "InvalidResourceSpec"
	ReasonContainerSetDrift Reason = "ContainerSetChanged"
	ReasonCapacity          Reason = "InsufficientNodeCapacity"
	ReasonMemorySafety      Reason = "MemoryUsageAboveSafeLimit"
	ReasonRuntimeFailure    Reason = "RuntimeUpdateFailed"
	ReasonRollback          Reason = "CompensatingRollback"
	ReasonCompleted         Reason = "ResizeCompleted"
	ReasonPodGone           Reason = "PodRemovedWhileDeferred"
)

// ContainerSpec is the node-relevant slice of corev1.Container. Immutable
// identity/template fields are carried explicitly so drift detection is
// possible without importing the Kubernetes API.
type ContainerSpec struct {
	// Name is the container name unique within the pod.
	Name string `json:"name"`
	// ContainerID is the runtime container ID (e.g. containerd://...). When
	// empty the coordinator falls back to Name as the runtime key.
	ContainerID string `json:"containerID,omitempty"`
	// Image is immutable for an in-place resize.
	Image string `json:"image,omitempty"`
	// Resources is Spec.Containers[].Resources: the desired requirements.
	Resources ResourceRequirements `json:"resources"`
	// Policy is the requested resize policy for this container.
	Policy ResizePolicy `json:"resizePolicy,omitempty"`
}

// RuntimeKey returns the key used to address the container in the Runtime.
func (c ContainerSpec) RuntimeKey() string {
	if c.ContainerID != "" {
		return c.ContainerID
	}
	return c.Name
}

// PodSpec is the node-relevant slice of a Pod spec used by a resize request.
// Pod identity fields (UID/Namespace/Name/NodeName) and container immutable
// fields must match the registered running pod; only Resources and
// ResizePolicy may differ across a resize.
type PodSpec struct {
	PodUID     string          `json:"podUID"`
	Namespace  string          `json:"namespace"`
	Name       string          `json:"name"`
	NodeName   string          `json:"nodeName"`
	Containers []ContainerSpec `json:"containers"`
}

// Container returns the container spec by name.
func (p PodSpec) Container(name string) (ContainerSpec, bool) {
	for _, c := range p.Containers {
		if c.Name == name {
			return c, true
		}
	}
	return ContainerSpec{}, false
}

// ResizeRequest is one concurrent resize submission for a running pod.
type ResizeRequest struct {
	// PodKey is the coordinator's unique pod key (typically the Pod UID).
	PodKey string `json:"podKey"`
	// Proposed is the full desired pod spec from the API server.
	Proposed PodSpec `json:"proposed"`
	// Priority orders the Deferred queue; larger values are evaluated first.
	// Ties are broken by submission sequence (FIFO).
	Priority int `json:"priority"`
	// SubmittedAt is used for diagnostics/ordering; zero means the clock is used.
	SubmittedAt time.Time `json:"submittedAt,omitempty"`
}

// ContainerChangeStatus is the per-container outcome inside a ResizeStatus.
type ContainerChangeStatus struct {
	Name      string               `json:"name"`
	Policy    ResizePolicy         `json:"policy"`
	From      ResourceRequirements `json:"from"`
	To        ResourceRequirements `json:"to"`
	Applied   bool                 `json:"applied"`
	Restarted bool                 `json:"restarted"`
	Message   string               `json:"message,omitempty"`
}

// ResizeStatus is the exported, point-in-time view of Status.Resize for one
// attempt. It is a DTO; the manager owns the mutable internal state.
type ResizeStatus struct {
	AttemptID   string                  `json:"attemptID"`
	Phase       ResizePhase             `json:"phase"`
	Reason      Reason                  `json:"reason,omitempty"`
	Message     string                  `json:"message,omitempty"`
	Priority    int                     `json:"priority"`
	Attempts    int                     `json:"attempts"`
	Changes     []ContainerChangeStatus `json:"changes,omitempty"`
	Queued      bool                    `json:"queued"`
	SubmittedAt time.Time               `json:"submittedAt"`
	StartedAt   time.Time               `json:"startedAt,omitempty"`
	UpdatedAt   time.Time               `json:"updatedAt"`
	CompletedAt time.Time               `json:"completedAt,omitempty"`
}

// PodSnapshot is a consistent exported view of a registered pod.
type PodSnapshot struct {
	Key       string               `json:"key"`
	PodUID    string               `json:"podUID"`
	Namespace string               `json:"namespace"`
	Name      string               `json:"name"`
	NodeName  string               `json:"nodeName"`
	QoS       QoSClass             `json:"qosClass"`
	Spec      PodSpec              `json:"spec"`
	Allocated map[string]Resources `json:"allocatedResources"`
	Resize    *ResizeStatus        `json:"resize,omitempty"`
}

// NodeSnapshot is a consistent exported view of node capacity accounting.
type NodeSnapshot struct {
	Name        string    `json:"name"`
	Capacity    Resources `json:"capacity"`
	Reserved    Resources `json:"reserved"`
	Allocatable Resources `json:"allocatable"`
	Allocated   Resources `json:"allocated"`
	Free        Resources `json:"free"`
	Queued      int       `json:"deferredQueueLength"`
}

// QueueItemView is an exported view of one deferred request in priority order.
type QueueItemView struct {
	Position    int       `json:"position"`
	PodKey      string    `json:"podKey"`
	PodName     string    `json:"podName"`
	Priority    int       `json:"priority"`
	Reason      Reason    `json:"reason"`
	Waiters     int       `json:"waitCount"`
	SubmittedAt time.Time `json:"submittedAt"`
}

// ReevalReport describes one deferred-queue re-evaluation pass.
type ReevalReport struct {
	Reason      string   `json:"reason"`
	Woken       []string `json:"wokenPodKeys"`
	StillQueued int      `json:"stillQueued"`
	Dropped     []string `json:"droppedPodKeys,omitempty"`
}

// ResizeResult is returned by SubmitResize. The error is non-nil only for hard
// validation or execution failures; a capacity deferral is a normal result
// with Phase == PhaseDeferred.
type ResizeResult struct {
	PodKey string       `json:"podKey"`
	Phase  ResizePhase  `json:"phase"`
	Status ResizeStatus `json:"status"`
	// Woken lists pod keys released from the Deferred queue by the
	// post-commit re-evaluation triggered by this submission (empty unless a
	// scale-down commit freed capacity).
	Woken []string `json:"woken,omitempty"`
}
