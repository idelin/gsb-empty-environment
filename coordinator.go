package snapshotcoord

import (
	"context"
	"sync"
	"time"
)

// CreateSnapshotRequest is the dynamic provisioning request sent to a CSI driver.
type CreateSnapshotRequest struct {
	Driver             string
	Namespace          string
	VolumeSnapshotName string
	SourcePVCName      string
}

// CreateSnapshotResult is the CSI-created snapshot identity and readiness state.
type CreateSnapshotResult struct {
	SnapshotHandle   string
	ReadyToUse       bool
	CreationTime     time.Time
	RestoreSizeBytes int64
}

// SnapshotDeleter is the minimal CSI deletion boundary required by the state machine.
type SnapshotDeleter interface {
	DeleteSnapshot(ctx context.Context, snapshotID string) error
}

// SnapshotCreator is the optional CSI dynamic creation boundary.
type SnapshotCreator interface {
	CreateSnapshot(ctx context.Context, request CreateSnapshotRequest) (CreateSnapshotResult, error)
}

// Phase describes the high-level state-machine outcome of one reconciliation.
type Phase string

const (
	PhasePending           Phase = "Pending"
	PhaseBinding           Phase = "Binding"
	PhaseReady             Phase = "Ready"
	PhaseBound             Phase = "Bound"
	PhaseDeleting          Phase = "Deleting"
	PhaseWaitingForClone   Phase = "WaitingForCloneProtection"
	PhaseWaitingForContent Phase = "WaitingForContentDeletion"
	PhaseCSIRetry          Phase = "CSIRetry"
	PhaseDeleted           Phase = "Deleted"
)

// ReconcileResult reports the transitions and blocking conditions observed by a reconcile call.
type ReconcileResult struct {
	Namespace       string
	SnapshotName    string
	Phase           Phase
	Bound           bool
	ReadyToUse      bool
	CloneReferences int
	ContentName     string
	ContentDeleted  bool
	SnapshotDeleted bool
}

// FinalizerAction identifies a finalizer mount or safe removal event.
type FinalizerAction string

const (
	FinalizerAdded   FinalizerAction = "Added"
	FinalizerRemoved FinalizerAction = "Removed"
)

// FinalizerEvent is an ordered audit event for finalizer lifecycle transitions.
type FinalizerEvent struct {
	Sequence   uint64
	At         time.Time
	ObjectKind string
	Namespace  string
	ObjectName string
	Finalizer  string
	Action     FinalizerAction
}

// FinalizerObserver receives synchronous finalizer transition events.
type FinalizerObserver func(FinalizerEvent)

// Option configures a Coordinator.
type Option func(*Coordinator)

// WithRetryPolicy configures CSI DeleteSnapshot retry backoff.
func WithRetryPolicy(policy RetryPolicy) Option {
	return func(c *Coordinator) { c.retry = policy }
}

// WithDefaultDeletionPolicy sets the policy used for dynamically created Content objects.
func WithDefaultDeletionPolicy(policy DeletionPolicy) Option {
	return func(c *Coordinator) { c.defaultPolicy = policy }
}

// WithClock overrides the clock used for deletion timestamps and event times.
func WithClock(now func() time.Time) Option {
	return func(c *Coordinator) {
		if now != nil {
			c.now = now
		}
	}
}

// WithSnapshotCreator supplies dynamic CSI creation. When the deleter also implements
// SnapshotCreator, NewCoordinator discovers it automatically.
func WithSnapshotCreator(creator SnapshotCreator) Option {
	return func(c *Coordinator) { c.creator = creator }
}

// WithDriverName records the driver name used on dynamically created Content.
func WithDriverName(driverName string) Option {
	return func(c *Coordinator) { c.driverName = driverName }
}

// WithFinalizerObserver installs an ordered finalizer audit observer.
func WithFinalizerObserver(observer FinalizerObserver) Option {
	return func(c *Coordinator) { c.observer = observer }
}

// Coordinator is the VolumeSnapshot coordination state machine. All exported operations are
// serialized by an internal mutex; Store and CSI implementations may additionally be concurrent.
type Coordinator struct {
	store         Store
	deleter       SnapshotDeleter
	creator       SnapshotCreator
	driverName    string
	defaultPolicy DeletionPolicy
	retry         RetryPolicy
	now           func() time.Time
	observer      FinalizerObserver
	finalizerSeq  uint64
	mu            sync.Mutex
}

// NewCoordinator creates a Coordinator. A nil store uses MemoryStore. The deleter is required
// for Delete-policy cleanup; dynamic creation is enabled when driver implements SnapshotCreator
// or WithSnapshotCreator is supplied.
func NewCoordinator(store Store, deleter SnapshotDeleter, options ...Option) *Coordinator {
	if store == nil {
		store = NewMemoryStore()
	}
	coordinator := &Coordinator{
		store:         store,
		deleter:       deleter,
		defaultPolicy: DeletionPolicyDelete,
		retry:         DefaultRetryPolicy(),
		now:           time.Now,
	}
	if creator, ok := deleter.(SnapshotCreator); ok {
		coordinator.creator = creator
	}
	for _, option := range options {
		option(coordinator)
	}
	if coordinator.now == nil {
		coordinator.now = time.Now
	}
	if coordinator.defaultPolicy == "" {
		coordinator.defaultPolicy = DeletionPolicyDelete
	}
	return coordinator
}

func (c *Coordinator) emitFinalizerEvent(kind, namespace, name, finalizer string, action FinalizerAction) {
	if c.observer == nil {
		return
	}
	c.finalizerSeq++
	c.observer(FinalizerEvent{
		Sequence:   c.finalizerSeq,
		At:         c.now().UTC(),
		ObjectKind: kind,
		Namespace:  namespace,
		ObjectName: name,
		Finalizer:  finalizer,
		Action:     action,
	})
}

func (c *Coordinator) addSnapshotFinalizer(snapshot *VolumeSnapshot, finalizer string) bool {
	if !snapshot.Meta.AddFinalizer(finalizer) {
		return false
	}
	c.emitFinalizerEvent(ObjectKindVolumeSnapshot, snapshot.Meta.Namespace, snapshot.Meta.Name, finalizer, FinalizerAdded)
	return true
}

func (c *Coordinator) removeSnapshotFinalizer(snapshot *VolumeSnapshot, finalizer string) bool {
	if !snapshot.Meta.RemoveFinalizer(finalizer) {
		return false
	}
	c.emitFinalizerEvent(ObjectKindVolumeSnapshot, snapshot.Meta.Namespace, snapshot.Meta.Name, finalizer, FinalizerRemoved)
	return true
}

func (c *Coordinator) addContentFinalizer(content *VolumeSnapshotContent, finalizer string) bool {
	if !content.Meta.AddFinalizer(finalizer) {
		return false
	}
	c.emitFinalizerEvent(ObjectKindVolumeSnapshotContent, "", content.Meta.Name, finalizer, FinalizerAdded)
	return true
}

func (c *Coordinator) removeContentFinalizer(content *VolumeSnapshotContent, finalizer string) bool {
	if !content.Meta.RemoveFinalizer(finalizer) {
		return false
	}
	c.emitFinalizerEvent(ObjectKindVolumeSnapshotContent, "", content.Meta.Name, finalizer, FinalizerRemoved)
	return true
}

// findClonePVCs returns namespace PVCs whose VolumeSnapshot data source is snapshot.
func (c *Coordinator) findClonePVCs(snapshot *VolumeSnapshot) ([]PersistentVolumeClaim, error) {
	pvcs, err := c.store.ListPersistentVolumeClaims(snapshot.Meta.Namespace)
	if err != nil {
		return nil, err
	}
	references := make([]PersistentVolumeClaim, 0)
	for _, pvc := range pvcs {
		if pvc.Spec.DataSource == nil {
			continue
		}
		if pvc.Spec.DataSource.Kind != "" && pvc.Spec.DataSource.Kind != KindVolumeSnapshot {
			continue
		}
		if pvc.Spec.DataSource.Name == snapshot.Meta.Name {
			references = append(references, pvc)
		}
	}
	return references, nil
}

func newReconcileResult(snapshot *VolumeSnapshot) *ReconcileResult {
	return &ReconcileResult{
		Namespace:    snapshot.Meta.Namespace,
		SnapshotName: snapshot.Meta.Name,
		Phase:        PhasePending,
	}
}
