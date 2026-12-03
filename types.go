package snapshotcoord

import "time"

const (
	// FinalizerVolumeSnapshotBoundProtection protects a VolumeSnapshot while its Content binding exists.
	FinalizerVolumeSnapshotBoundProtection = "volumesnapshot-bound-protection"
	// FinalizerVolumeSnapshotAsSourceProtection protects a snapshot referenced by a cloned PVC.
	FinalizerVolumeSnapshotAsSourceProtection = "volumesnapshot-as-source-protection"
	// FinalizerVolumeSnapshotContentBoundProtection protects a VolumeSnapshotContent until CSI cleanup finishes.
	FinalizerVolumeSnapshotContentBoundProtection = "volumesnapshotcontent-bound-protection"
)

const (
	// KindVolumeSnapshot is the Kubernetes-style data source kind used by clone PVCs.
	KindVolumeSnapshot = "VolumeSnapshot"

	ObjectKindVolumeSnapshot        = "VolumeSnapshot"
	ObjectKindVolumeSnapshotContent = "VolumeSnapshotContent"
)

// DeletionPolicy controls physical CSI snapshot cleanup when a Content is deleted.
type DeletionPolicy string

const (
	// DeletionPolicyDelete calls CSI DeleteSnapshot before releasing the Content finalizer.
	DeletionPolicyDelete DeletionPolicy = "Delete"
	// DeletionPolicyRetain releases the Content without deleting the physical CSI snapshot.
	DeletionPolicyRetain DeletionPolicy = "Retain"
)

// ObjectMeta contains the identity and deletion/finalizer state shared by Kubernetes-style objects.
type ObjectMeta struct {
	Namespace         string
	Name              string
	UID               string
	ResourceVersion   string
	Finalizers        []string
	DeletionTimestamp *time.Time
}

// HasFinalizer reports whether finalizer is present.
func (m *ObjectMeta) HasFinalizer(finalizer string) bool {
	for _, existing := range m.Finalizers {
		if existing == finalizer {
			return true
		}
	}
	return false
}

// AddFinalizer appends finalizer and reports whether the metadata changed.
func (m *ObjectMeta) AddFinalizer(finalizer string) bool {
	if m.HasFinalizer(finalizer) {
		return false
	}
	m.Finalizers = append(m.Finalizers, finalizer)
	return true
}

// RemoveFinalizer removes one finalizer and reports whether the metadata changed.
func (m *ObjectMeta) RemoveFinalizer(finalizer string) bool {
	if !m.HasFinalizer(finalizer) {
		return false
	}
	remaining := make([]string, 0, len(m.Finalizers))
	for _, existing := range m.Finalizers {
		if existing == finalizer {
			continue
		}
		remaining = append(remaining, existing)
	}
	m.Finalizers = remaining
	return true
}

// MarkDeletion sets the deletion timestamp once and reports whether it changed.
func (m *ObjectMeta) MarkDeletion(now time.Time) bool {
	if m.DeletionTimestamp != nil {
		return false
	}
	timestamp := now.UTC()
	m.DeletionTimestamp = &timestamp
	return true
}

// VolumeSnapshot is the namespace-scoped snapshot coordination object.
type VolumeSnapshot struct {
	Meta   ObjectMeta
	Spec   VolumeSnapshotSpec
	Status VolumeSnapshotStatus
}

// VolumeSnapshotSpec describes dynamic PVC sourcing or a static Content name.
type VolumeSnapshotSpec struct {
	ClassName string
	Source    VolumeSnapshotSource
}

// VolumeSnapshotSource identifies the source PVC for dynamic creation or the prebound Content.
type VolumeSnapshotSource struct {
	PersistentVolumeClaimName string
	VolumeSnapshotContentName string
}

// VolumeSnapshotStatus contains controller-owned binding and readiness state.
type VolumeSnapshotStatus struct {
	BoundVolumeSnapshotContentName string
	ReadyToUse                     bool
	CreationTime                   *time.Time
	RestoreSizeBytes               int64
	Message                        string
}

// VolumeSnapshotContent is the cluster-scoped binding and CSI snapshot record.
type VolumeSnapshotContent struct {
	Meta   ObjectMeta
	Spec   VolumeSnapshotContentSpec
	Status VolumeSnapshotContentStatus
}

// VolumeSnapshotContentSpec contains the deletion policy and reverse reference to a Snapshot.
type VolumeSnapshotContentSpec struct {
	Driver            string
	DeletionPolicy    DeletionPolicy
	VolumeSnapshotRef VolumeSnapshotRef
	SourceHandle      string
}

// VolumeSnapshotRef is the required reverse pointer from Content to Snapshot identity.
type VolumeSnapshotRef struct {
	Namespace string
	Name      string
	UID       string
}

// MatchesIdentity reports whether the ref points at the exact namespace/name/UID.
func (r VolumeSnapshotRef) MatchesIdentity(snapshot *VolumeSnapshot) bool {
	return snapshot != nil &&
		r.Namespace == snapshot.Meta.Namespace &&
		r.Name == snapshot.Meta.Name &&
		r.UID == snapshot.Meta.UID &&
		r.UID != ""
}

// VolumeSnapshotContentStatus contains CSI-provided readiness and handle information.
type VolumeSnapshotContentStatus struct {
	SnapshotHandle   string
	ReadyToUse       bool
	CreationTime     *time.Time
	RestoreSizeBytes int64
	Message          string
}

// CSISnapshotHandle returns the handle available for DeleteSnapshot.
func (c *VolumeSnapshotContent) CSISnapshotHandle() string {
	if c == nil {
		return ""
	}
	if c.Status.SnapshotHandle != "" {
		return c.Status.SnapshotHandle
	}
	return c.Spec.SourceHandle
}

// PersistentVolumeClaim is the clone source consumer object modeled by the state machine.
type PersistentVolumeClaim struct {
	Meta ObjectMeta
	Spec PersistentVolumeClaimSpec
}

// PersistentVolumeClaimSpec contains the optional VolumeSnapshot data source.
type PersistentVolumeClaimSpec struct {
	DataSource *PVCDataSource
}

// PVCDataSource identifies a VolumeSnapshot used to clone a new PVC.
type PVCDataSource struct {
	Kind      string
	APIGroup  string
	Name      string
	Namespace string
}

// ClonePVCRequest is the safe entry point for creating a cloned PVC from a snapshot.
type ClonePVCRequest struct {
	Namespace    string
	Name         string
	SnapshotName string
	UID          string
}
