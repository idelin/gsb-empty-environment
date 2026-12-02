// Package statefulset implements a deterministic, standard-library-only
// StatefulSet reconcile state machine for a cloud-native orchestration
// control plane.
//
// The package models the control-loop decisions of a StatefulSet controller:
// strictly ordered replica numbering (0..N-1), readiness gates, the
// RollingUpdate Partition canary boundary, OnDelete versus RollingUpdate
// update modes, maxUnavailable bounded concurrency, PVC retain/reclaim
// decisions under persistentVolumeClaimRetentionPolicy, and safe rollback
// from a stuck bad revision.
//
// The Reconciler is driven by repeated Reconcile calls against a Store. A
// production deployment implements Store against the Kubernetes API; the
// companion package sim provides an in-memory cluster with fault injection
// and a runnable verification suite.
package statefulset

import "errors"

// PodManagementPolicy mirrors StatefulSet.spec.podManagementPolicy.
type PodManagementPolicy string

const (
	// OrderedReady creates replicas in ascending ordinal order and blocks
	// creation of ordinal k+1 until ordinal k is observed Ready. Scale-down
	// and rolling rebuilds proceed one step at a time in descending ordinal
	// order, waiting for each step to settle.
	OrderedReady PodManagementPolicy = "OrderedReady"
	// Parallel creates and deletes replicas concurrently without readiness
	// gating between ordinals.
	Parallel PodManagementPolicy = "Parallel"
)

// UpdateMode mirrors StatefulSet.spec.updateStrategy.type.
type UpdateMode string

const (
	// RollingUpdateMode proactively rebuilds outdated replicas, honoring
	// RollingUpdate.Partition and MaxUnavailable.
	RollingUpdateMode UpdateMode = "RollingUpdate"
	// OnDeleteMode applies a new template only when a replica is deleted
	// and recreated (for example by an injected failure or manual deletion).
	OnDeleteMode UpdateMode = "OnDelete"
)

// RetentionAction mirrors the retention policy values.
type RetentionAction string

const (
	// RetainPVC keeps the PVC when the triggering event occurs.
	RetainPVC RetentionAction = "Retain"
	// DeletePVC reclaims the PVC when the triggering event occurs.
	DeletePVC RetentionAction = "Delete"
)

// PodPhase is the coarse lifecycle phase of one replica.
type PodPhase string

const (
	PodPending     PodPhase = "Pending"
	PodRunning     PodPhase = "Running"
	PodTerminating PodPhase = "Terminating"
)

// ActionKind identifies a mutating action issued by the reconciler.
type ActionKind string

const (
	ActionCreatePVC ActionKind = "CreatePVC"
	ActionDeletePVC ActionKind = "DeletePVC"
	ActionCreatePod ActionKind = "CreatePod"
	ActionDeletePod ActionKind = "DeletePod"
)

// Reason labels explain why an action was issued and are useful for audits
// and invariant verification.
const (
	ReasonCreate       = "create"
	ReasonScaleDown    = "scale-down"
	ReasonRollout      = "rolling-update"
	ReasonRollback     = "rollback"
	ReasonDeleteSTS    = "delete-statefulset"
	ReasonPVCRetention = "pvc-retention"
)

// Sentinel errors returned by the state machine.
var (
	ErrInvalidSpec        = errors.New("statefulset: invalid spec")
	ErrRevisionNotFound   = errors.New("statefulset: revision not found")
	ErrNoPreviousRevision = errors.New("statefulset: no previous revision")
	ErrRollbackNoChange   = errors.New("statefulset: rollback target matches current template")
	ErrRollbackUnsafe     = errors.New("statefulset: rollback refused because the rollout is not stuck or unhealthy; pass force to override")
	ErrReconcileFailed    = errors.New("statefulset: reconcile failed")
)

// Template is the immutable pod template identity. Version is the logical
// revision key used to decide whether a replica is up to date (for example
// "v1" or "v2-bad").
type Template struct {
	Image   string
	Version string
}

// PVCRetentionPolicy mirrors
// StatefulSet.spec.persistentVolumeClaimRetentionPolicy.
type PVCRetentionPolicy struct {
	// WhenScaled decides PVC fate when a replica is removed by scale-down.
	WhenScaled RetentionAction
	// WhenDeleted decides PVC fate when the whole StatefulSet is deleted.
	WhenDeleted RetentionAction
}

// RollingUpdateSpec mirrors
// StatefulSet.spec.updateStrategy.rollingUpdate.
type RollingUpdateSpec struct {
	// Partition is the canary boundary: only ordinals >= Partition are
	// eligible for proactive rolling update. nil means 0 (all ordinals).
	Partition *int
	// MaxUnavailable caps the number of update-target replicas that may be
	// concurrently unavailable (terminating or not yet Ready on the new
	// revision). Zero selects the policy default: 1 for OrderedReady (strict
	// one-at-a-time), unbounded for Parallel.
	MaxUnavailable int
}

// UpdateStrategy mirrors StatefulSet.spec.updateStrategy.
type UpdateStrategy struct {
	Mode          UpdateMode
	RollingUpdate RollingUpdateSpec
}

// Spec is the desired StatefulSet configuration reconciled by Reconciler.
type Spec struct {
	Name            string
	Replicas        int
	Policy          PodManagementPolicy
	Update          UpdateStrategy
	Retention       PVCRetentionPolicy
	Template        Template
	VolumeName      string
	StuckAfterTicks int64
}

// Revision is an immutable template revision in the rollout history. Every
// template change and every rollback appends a new revision.
type Revision struct {
	ID          int
	Version     string
	Image       string
	CreatedTick int64
	Cause       string
}

// PodView is the observed state of one replica as returned by Store.
type PodView struct {
	Ordinal    int
	Name       string
	Revision   string
	RevisionID int
	Phase      PodPhase
	Ready      bool
	Deleting   bool
	PVCName    string
	BornTick   int64
}

// PVCView is the observed state of one persistent volume claim.
type PVCView struct {
	Name       string
	Ordinal    int
	VolumeName string
	Bound      bool
}

// PodSpec is the desired pod passed to Store.CreatePod.
type PodSpec struct {
	Ordinal    int
	Name       string
	Template   Template
	RevisionID int
	PVCName    string
}

// PVCSpec is the desired PVC passed to Store.CreatePVC.
type PVCSpec struct {
	Name       string
	Ordinal    int
	VolumeName string
}

// Store is the control-plane boundary the reconciler reads from and writes
// through. A production implementation talks to the Kubernetes API;
// sim.Cluster is an in-memory deterministic implementation with fault
// injection.
type Store interface {
	ListPods() ([]PodView, error)
	ListPVCs() ([]PVCView, error)
	CreatePod(PodSpec) error
	DeletePod(ordinal int) error
	CreatePVC(PVCSpec) error
	DeletePVC(name string) error
}

// ActionRecord is one auditable mutation issued during a Reconcile pass.
type ActionRecord struct {
	Seq      int
	Tick     int64
	Kind     ActionKind
	Ordinal  int
	Name     string
	Revision string
	Reason   string
}

// Event is a lifecycle milestone emitted by the state machine.
type Event struct {
	Tick    int64
	Kind    string
	Message string
}

// Event kinds.
const (
	EventRevisionUpdated   = "RevisionUpdated"
	EventRollbackStarted   = "RollbackStarted"
	EventRollbackCompleted = "RollbackCompleted"
	EventStuck             = "RolloutStuck"
	EventDeleting          = "StatefulSetDeleting"
	EventPVCRetention      = "PVCRetentionDecision"
)

// Status is the reconciler's computed view of the rollout.
type Status struct {
	Tick                 int64
	Replicas             int
	Policy               PodManagementPolicy
	UpdateMode           UpdateMode
	Partition            int
	ConfiguredMaxUnavail int
	EffectiveMaxUnavail  int
	DesiredVersion       string
	PodCount             int
	ReadyReplicas        int
	UpdatedReady         int
	Terminating          int
	PVCCount             int
	RolloutActive        bool
	RollbackActive       bool
	RollbackRevision     int
	Stuck                bool
	StuckReason          string
	Deleting             bool
	DeletionComplete     bool
}

// Report is the result of one Reconcile pass.
type Report struct {
	Tick    int64
	Actions []ActionRecord
	Status  Status
}
