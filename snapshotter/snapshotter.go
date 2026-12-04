package snapshotter

import (
	"fmt"
	"os"
	"path/filepath"
	"sync"
	"time"
)

// Config configures a Snapshotter. Root is the directory in which snapshot
// layer directories are materialized. Clock is optional and is primarily
// useful for deterministic lease-expiry tests.
type Config struct {
	Root  string
	Clock func() time.Time
}

// Snapshotter owns snapshot metadata and the lease namespace. Its zero value
// is not usable; construct one with New, NewSnapshotter, or NewWithConfig.
type Snapshotter struct {
	mu sync.Mutex

	root    string
	persist bool
	clock   func() time.Time

	aliases map[string]*snapshotRecord
	byID    map[string]*snapshotRecord
	leases  map[string]*Lease
	nextID  uint64
}

// NewSnapshotter creates a Snapshotter rooted at root. If root is empty,
// metadata operations work in memory and no layer directories are created.
func NewSnapshotter(root string) *Snapshotter {
	return New(root)
}

// New creates a Snapshotter rooted at root.
func New(root string) *Snapshotter {
	return NewWithConfig(Config{Root: root})
}

// NewWithClock creates a Snapshotter with a caller-supplied clock.
func NewWithClock(root string, clock func() time.Time) *Snapshotter {
	return NewWithConfig(Config{Root: root, Clock: clock})
}

// NewWithConfig creates a Snapshotter from cfg.
func NewWithConfig(cfg Config) *Snapshotter {
	clock := cfg.Clock
	if clock == nil {
		clock = time.Now
	}
	root := cfg.Root
	if root != "" {
		root = filepath.Clean(root)
	}
	return &Snapshotter{
		root:    root,
		persist: root != "",
		clock:   clock,
		aliases: make(map[string]*snapshotRecord),
		byID:    make(map[string]*snapshotRecord),
		leases:  make(map[string]*Lease),
	}
}

// Root returns the configured layer root.
func (s *Snapshotter) Root() string {
	return s.root
}

// Prepare creates a writable Active snapshot with the given temporary key.
// An empty parent creates a root writable snapshot. A non-empty parent must
// exist and be Committed.
func (s *Snapshotter) Prepare(key, parent string, options ...Option) error {
	return s.create(Active, key, parent, applyOptions(options))
}

// View creates a read-only View snapshot. An empty parent creates a read-only
// empty view. A non-empty parent must exist and be Committed.
func (s *Snapshotter) View(key, parent string, options ...Option) error {
	return s.create(View, key, parent, applyOptions(options))
}

// PrepareWithOptions is the non-variadic form of Prepare.
func (s *Snapshotter) PrepareWithOptions(key, parent string, opts SnapshotOptions) error {
	return s.create(Active, key, parent, opts)
}

// ViewWithOptions is the non-variadic form of View.
func (s *Snapshotter) ViewWithOptions(key, parent string, opts SnapshotOptions) error {
	return s.create(View, key, parent, opts)
}

func (s *Snapshotter) create(state State, key, parent string, opts SnapshotOptions) error {
	if key == "" {
		return invalidArgument("snapshot key must not be empty")
	}
	if state != Active && state != View {
		return fmt.Errorf("%w: cannot create state %s", ErrInvalidState, state)
	}
	if err := validateLabelNames(opts.Labels); err != nil {
		return err
	}

	now := s.clock()
	s.mu.Lock()
	defer s.mu.Unlock()

	if _, exists := s.aliases[key]; exists {
		return fmt.Errorf("%w: snapshot key %q", ErrAlreadyExists, key)
	}

	var parentRecord *snapshotRecord
	if parent != "" {
		parentRecord = s.aliases[parent]
		if parentRecord == nil {
			return fmt.Errorf("%w: %q", ErrParentNotFound, parent)
		}
		if parentRecord.State != Committed {
			return fmt.Errorf("%w: %q is %s", ErrInvalidParent, parent, parentRecord.State)
		}
	}
	if opts.LeaseID != "" {
		if err := s.requireActiveLeaseLocked(opts.LeaseID, now); err != nil {
			return err
		}
	}

	id := fmt.Sprintf("snap-%d", s.nextID+1)
	s.nextID++
	record := &snapshotRecord{
		Snapshot: Snapshot{
			ID:        id,
			Key:       key,
			State:     state,
			LeaseID:   opts.LeaseID,
			Labels:    copyLabels(opts.Labels),
			CreatedAt: now,
			UpdatedAt: now,
		},
		seq: s.nextID,
	}
	if parentRecord != nil {
		record.parentID = parentRecord.ID
		record.Parent = parentRecord.Name
	}

	if err := s.createLayerDirs(record); err != nil {
		return fmt.Errorf("snapshotter: create layer directories: %w", err)
	}

	s.byID[record.ID] = record
	s.aliases[key] = record
	return nil
}

// Commit atomically freezes an Active snapshot, removes its temporary key,
// and publishes it under name. Views and name collisions are rejected.
func (s *Snapshotter) Commit(name, key string) error {
	if name == "" {
		return invalidArgument("committed name must not be empty")
	}
	if key == "" {
		return invalidArgument("snapshot key must not be empty")
	}

	now := s.clock()
	s.mu.Lock()
	defer s.mu.Unlock()

	record := s.aliases[key]
	if record == nil {
		return fmt.Errorf("%w: snapshot key %q", ErrNotFound, key)
	}
	if record.State != Active {
		return fmt.Errorf("%w: cannot commit %s snapshot %q", ErrInvalidState, record.State, key)
	}
	if existing := s.aliases[name]; existing != nil {
		return fmt.Errorf("%w: committed name %q", ErrAlreadyExists, name)
	}

	delete(s.aliases, key)
	record.Key = ""
	record.Name = name
	record.State = Committed
	record.UpdatedAt = now
	s.aliases[name] = record
	return nil
}

// Remove deletes a leaf snapshot. Active, View, and Committed leaves are all
// removable; any snapshot with at least one child is rejected.
func (s *Snapshotter) Remove(key string) error {
	if key == "" {
		return invalidArgument("snapshot key must not be empty")
	}

	s.mu.Lock()
	defer s.mu.Unlock()

	record := s.aliases[key]
	if record == nil {
		return fmt.Errorf("%w: snapshot %q", ErrNotFound, key)
	}
	if s.hasChildrenLocked(record.ID) {
		return fmt.Errorf("%w: snapshot %q", ErrHasChildren, key)
	}

	if err := s.removeLayerDirs(record); err != nil {
		return fmt.Errorf("snapshotter: remove layer directories: %w", err)
	}
	s.deleteRecordLocked(record)
	return nil
}

// Stat returns a copy of snapshot metadata addressable by key or committed
// name.
func (s *Snapshotter) Stat(key string) (Snapshot, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	record := s.aliases[key]
	if record == nil {
		return Snapshot{}, fmt.Errorf("%w: snapshot %q", ErrNotFound, key)
	}
	return cloneRecord(record), nil
}

// List returns metadata for every snapshot in creation order.
func (s *Snapshotter) List() []Snapshot {
	s.mu.Lock()
	defer s.mu.Unlock()

	ids := sortedSnapshotIDs(s.byID)
	result := make([]Snapshot, 0, len(ids))
	for _, id := range ids {
		result = append(result, cloneRecord(s.byID[id]))
	}
	return result
}

// Ancestors returns the parent chain from the nearest parent to the oldest
// ancestor. The snapshot itself is not included.
func (s *Snapshotter) Ancestors(key string) ([]Snapshot, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	record := s.aliases[key]
	if record == nil {
		return nil, fmt.Errorf("%w: snapshot %q", ErrNotFound, key)
	}
	chain, err := s.parentChainLocked(record, false)
	if err != nil {
		return nil, err
	}
	result := make([]Snapshot, 0, len(chain))
	for _, item := range chain {
		result = append(result, cloneRecord(item))
	}
	return result, nil
}

// LayerPath returns the filesystem path holding the snapshot's own layer data.
func (s *Snapshotter) LayerPath(key string) (string, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	record := s.aliases[key]
	if record == nil {
		return "", fmt.Errorf("%w: snapshot %q", ErrNotFound, key)
	}
	return s.layerPath(record.ID), nil
}

// Path is an alias for LayerPath.
func (s *Snapshotter) Path(key string) (string, error) {
	return s.LayerPath(key)
}

// WorkPath returns the OverlayFS work directory for an Active snapshot.
func (s *Snapshotter) WorkPath(key string) (string, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	record := s.aliases[key]
	if record == nil {
		return "", fmt.Errorf("%w: snapshot %q", ErrNotFound, key)
	}
	if record.State != Active {
		return "", fmt.Errorf("%w: snapshot %q is not Active", ErrInvalidState, key)
	}
	return s.workPath(record.ID), nil
}

// UpdateLabels merges labels into a snapshot's metadata. An empty value
// removes the corresponding label.
func (s *Snapshotter) UpdateLabels(key string, labels map[string]string) error {
	now := s.clock()
	s.mu.Lock()
	defer s.mu.Unlock()

	record := s.aliases[key]
	if record == nil {
		return fmt.Errorf("%w: snapshot %q", ErrNotFound, key)
	}
	if err := validateLabelNames(labels); err != nil {
		return err
	}
	if len(labels) > 0 && record.Labels == nil {
		record.Labels = make(map[string]string)
	}
	for name, value := range labels {
		if value == "" {
			delete(record.Labels, name)
			continue
		}
		record.Labels[name] = value
	}
	record.UpdatedAt = now
	return nil
}

// SetLabel sets one label. An empty value removes the label.
func (s *Snapshotter) SetLabel(key, name, value string) error {
	if name == "" {
		return invalidArgument("label name must not be empty")
	}
	return s.UpdateLabels(key, map[string]string{name: value})
}

// Labels returns a copy of a snapshot's labels.
func (s *Snapshotter) Labels(key string) (map[string]string, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	record := s.aliases[key]
	if record == nil {
		return nil, fmt.Errorf("%w: snapshot %q", ErrNotFound, key)
	}
	return copyLabels(record.Labels), nil
}

func (s *Snapshotter) hasChildrenLocked(id string) bool {
	for _, record := range s.byID {
		if record.parentID == id {
			return true
		}
	}
	return false
}

func (s *Snapshotter) deleteRecordLocked(record *snapshotRecord) {
	if record.Key != "" {
		delete(s.aliases, record.Key)
	}
	if record.Name != "" {
		delete(s.aliases, record.Name)
	}
	delete(s.byID, record.ID)
}

func (s *Snapshotter) parentChainLocked(record *snapshotRecord, includeSelf bool) ([]*snapshotRecord, error) {
	result := make([]*snapshotRecord, 0, 8)
	current := record
	if !includeSelf {
		if record.parentID == "" {
			return result, nil
		}
		current = s.byID[record.parentID]
	}

	for current != nil {
		result = append(result, current)
		if len(result) > len(s.byID) {
			return nil, fmt.Errorf("%w: parent cycle at snapshot %q", ErrInvalidParent, current.ID)
		}
		if current.parentID == "" {
			break
		}
		current = s.byID[current.parentID]
		if current == nil {
			return nil, fmt.Errorf("%w: broken parent chain at %q", ErrParentNotFound, record.ID)
		}
	}
	return result, nil
}

func (s *Snapshotter) snapshotDir(id string) string {
	if s.root == "" {
		return filepath.Join("snapshots", id)
	}
	return filepath.Join(s.root, "snapshots", id)
}

func (s *Snapshotter) layerPath(id string) string {
	return filepath.Join(s.snapshotDir(id), "fs")
}

func (s *Snapshotter) workPath(id string) string {
	return filepath.Join(s.snapshotDir(id), "work")
}

func (s *Snapshotter) createLayerDirs(record *snapshotRecord) error {
	if !s.persist {
		return nil
	}
	dir := s.snapshotDir(record.ID)
	if err := os.MkdirAll(s.layerPath(record.ID), 0o755); err != nil {
		return err
	}
	if record.State == Active {
		if err := os.MkdirAll(s.workPath(record.ID), 0o755); err != nil {
			_ = os.RemoveAll(dir)
			return err
		}
	}
	return nil
}

func (s *Snapshotter) removeLayerDirs(record *snapshotRecord) error {
	if !s.persist {
		return nil
	}
	return os.RemoveAll(s.snapshotDir(record.ID))
}
