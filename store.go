package snapshotcoord

import (
	"fmt"
	"maps"
	"slices"
	"sync"
	"time"
)

// Store is the persistence boundary used by the state machine. Production callers can implement
// it against Kubernetes API objects; MemoryStore is provided for tests and embedded use.
type Store interface {
	GetVolumeSnapshot(namespace, name string) (*VolumeSnapshot, error)
	PutVolumeSnapshot(snapshot *VolumeSnapshot) error
	DeleteVolumeSnapshot(namespace, name string) error

	GetVolumeSnapshotContent(name string) (*VolumeSnapshotContent, error)
	PutVolumeSnapshotContent(content *VolumeSnapshotContent) error
	DeleteVolumeSnapshotContent(name string) error

	GetPersistentVolumeClaim(namespace, name string) (*PersistentVolumeClaim, error)
	PutPersistentVolumeClaim(pvc *PersistentVolumeClaim) error
	DeletePersistentVolumeClaim(namespace, name string) error
	ListPersistentVolumeClaims(namespace string) ([]PersistentVolumeClaim, error)
}

// MemoryStore is a concurrency-safe in-memory Store. Reads and writes return deep copies so
// callers cannot mutate stored state outside the coordinator's locking protocol.
type MemoryStore struct {
	mu        sync.RWMutex
	snapshots map[string]*VolumeSnapshot
	contents  map[string]*VolumeSnapshotContent
	pvcs      map[string]*PersistentVolumeClaim
}

// NewMemoryStore creates an empty MemoryStore.
func NewMemoryStore() *MemoryStore {
	return &MemoryStore{
		snapshots: make(map[string]*VolumeSnapshot),
		contents:  make(map[string]*VolumeSnapshotContent),
		pvcs:      make(map[string]*PersistentVolumeClaim),
	}
}

func namespacedKey(namespace, name string) string {
	return namespace + "\x00" + name
}

func cloneTime(value *time.Time) *time.Time {
	if value == nil {
		return nil
	}
	cloned := *value
	return &cloned
}

func cloneStrings(values []string) []string {
	return slices.Clone(values)
}

func cloneSnapshot(in *VolumeSnapshot) *VolumeSnapshot {
	if in == nil {
		return nil
	}
	out := *in
	out.Meta.Finalizers = cloneStrings(in.Meta.Finalizers)
	out.Meta.DeletionTimestamp = cloneTime(in.Meta.DeletionTimestamp)
	out.Status.CreationTime = cloneTime(in.Status.CreationTime)
	return &out
}

func cloneContent(in *VolumeSnapshotContent) *VolumeSnapshotContent {
	if in == nil {
		return nil
	}
	out := *in
	out.Meta.Finalizers = cloneStrings(in.Meta.Finalizers)
	out.Meta.DeletionTimestamp = cloneTime(in.Meta.DeletionTimestamp)
	out.Spec.VolumeSnapshotRef = in.Spec.VolumeSnapshotRef
	out.Status.CreationTime = cloneTime(in.Status.CreationTime)
	return &out
}

func clonePVC(in *PersistentVolumeClaim) *PersistentVolumeClaim {
	if in == nil {
		return nil
	}
	out := *in
	out.Meta.Finalizers = cloneStrings(in.Meta.Finalizers)
	out.Meta.DeletionTimestamp = cloneTime(in.Meta.DeletionTimestamp)
	if in.Spec.DataSource != nil {
		dataSource := *in.Spec.DataSource
		out.Spec.DataSource = &dataSource
	}
	return &out
}

// GetVolumeSnapshot returns a deep copy of the named Snapshot.
func (s *MemoryStore) GetVolumeSnapshot(namespace, name string) (*VolumeSnapshot, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	snapshot, ok := s.snapshots[namespacedKey(namespace, name)]
	if !ok {
		return nil, fmt.Errorf("%w: VolumeSnapshot %s/%s", ErrNotFound, namespace, name)
	}
	return cloneSnapshot(snapshot), nil
}

// PutVolumeSnapshot stores a deep copy of the Snapshot.
func (s *MemoryStore) PutVolumeSnapshot(snapshot *VolumeSnapshot) error {
	if snapshot == nil {
		return ErrInvalidRequest
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.snapshots[namespacedKey(snapshot.Meta.Namespace, snapshot.Meta.Name)] = cloneSnapshot(snapshot)
	return nil
}

// DeleteVolumeSnapshot removes a Snapshot.
func (s *MemoryStore) DeleteVolumeSnapshot(namespace, name string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	key := namespacedKey(namespace, name)
	if _, ok := s.snapshots[key]; !ok {
		return fmt.Errorf("%w: VolumeSnapshot %s/%s", ErrNotFound, namespace, name)
	}
	delete(s.snapshots, key)
	return nil
}

// GetVolumeSnapshotContent returns a deep copy of the named Content.
func (s *MemoryStore) GetVolumeSnapshotContent(name string) (*VolumeSnapshotContent, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	content, ok := s.contents[name]
	if !ok {
		return nil, fmt.Errorf("%w: VolumeSnapshotContent %s", ErrNotFound, name)
	}
	return cloneContent(content), nil
}

// PutVolumeSnapshotContent stores a deep copy of the Content.
func (s *MemoryStore) PutVolumeSnapshotContent(content *VolumeSnapshotContent) error {
	if content == nil {
		return ErrInvalidRequest
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.contents[content.Meta.Name] = cloneContent(content)
	return nil
}

// DeleteVolumeSnapshotContent removes a Content.
func (s *MemoryStore) DeleteVolumeSnapshotContent(name string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if _, ok := s.contents[name]; !ok {
		return fmt.Errorf("%w: VolumeSnapshotContent %s", ErrNotFound, name)
	}
	delete(s.contents, name)
	return nil
}

// GetPersistentVolumeClaim returns a deep copy of the named PVC.
func (s *MemoryStore) GetPersistentVolumeClaim(namespace, name string) (*PersistentVolumeClaim, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	pvc, ok := s.pvcs[namespacedKey(namespace, name)]
	if !ok {
		return nil, fmt.Errorf("%w: PersistentVolumeClaim %s/%s", ErrNotFound, namespace, name)
	}
	return clonePVC(pvc), nil
}

// PutPersistentVolumeClaim stores a deep copy of the PVC.
func (s *MemoryStore) PutPersistentVolumeClaim(pvc *PersistentVolumeClaim) error {
	if pvc == nil {
		return ErrInvalidRequest
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.pvcs[namespacedKey(pvc.Meta.Namespace, pvc.Meta.Name)] = clonePVC(pvc)
	return nil
}

// DeletePersistentVolumeClaim removes a PVC.
func (s *MemoryStore) DeletePersistentVolumeClaim(namespace, name string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	key := namespacedKey(namespace, name)
	if _, ok := s.pvcs[key]; !ok {
		return fmt.Errorf("%w: PersistentVolumeClaim %s/%s", ErrNotFound, namespace, name)
	}
	delete(s.pvcs, key)
	return nil
}

// ListPersistentVolumeClaims returns deep copies of all PVCs in a namespace, sorted by name.
func (s *MemoryStore) ListPersistentVolumeClaims(namespace string) ([]PersistentVolumeClaim, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	items := make([]PersistentVolumeClaim, 0)
	for _, pvc := range s.pvcs {
		if pvc.Meta.Namespace == namespace {
			items = append(items, *clonePVC(pvc))
		}
	}
	slices.SortFunc(items, func(a, b PersistentVolumeClaim) int {
		if a.Meta.Name < b.Meta.Name {
			return -1
		}
		if a.Meta.Name > b.Meta.Name {
			return 1
		}
		return 0
	})
	return items, nil
}

// SnapshotMap is a test/inspection helper for callers that need direct state inventory.
func (s *MemoryStore) SnapshotMap() map[string]*VolumeSnapshot {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return maps.Clone(s.snapshots)
}
