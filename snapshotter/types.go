package snapshotter

import (
	"errors"
	"fmt"
	"sort"
	"strings"
	"time"
)

// State is one of the three metadata states in a Snapshotter tree.
type State string

const (
	// Active is a writable snapshot created by Prepare.
	Active State = "Active"
	// Committed is an immutable snapshot created by Commit.
	Committed State = "Committed"
	// View is a read-only snapshot created by View.
	View State = "View"
)

// Compatibility aliases for callers that prefer Kind or State-prefixed names.
const (
	KindActive    = Active
	KindCommitted = Committed
	KindView      = View

	StateActive    = Active
	StateCommitted = Committed
	StateView      = View
)

// LabelGCRef is a label that explicitly pins one or more snapshots. The value
// may contain multiple snapshot keys or names separated by commas or spaces.
// A pinned snapshot protects its complete ancestor chain.
const LabelGCRef = "gc.ref"

var (
	// ErrNotFound means the requested snapshot or lease does not exist.
	ErrNotFound = errors.New("snapshotter: not found")
	// ErrAlreadyExists means a key or committed name is already in use.
	ErrAlreadyExists = errors.New("snapshotter: already exists")
	// ErrInvalidState means the operation is not legal for the current state.
	ErrInvalidState = errors.New("snapshotter: invalid state")
	// ErrInvalidParent means the parent exists but is not Committed.
	ErrInvalidParent = errors.New("snapshotter: parent must be committed")
	// ErrParentNotFound means the requested parent does not exist.
	ErrParentNotFound = errors.New("snapshotter: parent not found")
	// ErrHasChildren means a non-leaf snapshot cannot be removed.
	ErrHasChildren = errors.New("snapshotter: snapshot has children")
	// ErrInvalidArgument means an empty or malformed argument was supplied.
	ErrInvalidArgument = errors.New("snapshotter: invalid argument")
	// ErrLeaseNotFound means the requested lease does not exist.
	ErrLeaseNotFound = errors.New("snapshotter: lease not found")
	// ErrLeaseExpired means a lease exists but is no longer active.
	ErrLeaseExpired = errors.New("snapshotter: lease expired")
)

// Snapshot is an immutable-at-read copy of snapshot metadata.
type Snapshot struct {
	ID        string            `json:"id"`
	Key       string            `json:"key,omitempty"`
	Name      string            `json:"name,omitempty"`
	Parent    string            `json:"parent,omitempty"`
	State     State             `json:"state"`
	LeaseID   string            `json:"lease,omitempty"`
	Labels    map[string]string `json:"labels,omitempty"`
	CreatedAt time.Time         `json:"createdAt"`
	UpdatedAt time.Time         `json:"updatedAt"`
}

// Identifier returns the externally addressable name of a snapshot. Committed
// snapshots are addressed by name; active and view snapshots by temporary key.
func (s Snapshot) Identifier() string {
	if s.Name != "" {
		return s.Name
	}
	return s.Key
}

// Kind returns the snapshot's state.
func (s Snapshot) Kind() State {
	return s.State
}

// Lease is an active protection root for snapshots created or associated
// while the lease is alive.
type Lease struct {
	ID        string            `json:"id"`
	CreatedAt time.Time         `json:"createdAt"`
	ExpiresAt time.Time         `json:"expiresAt"`
	Labels    map[string]string `json:"labels,omitempty"`
}

// ActiveAt reports whether the lease is alive at now. A zero ExpiresAt means
// the lease has no automatic expiry.
func (l Lease) ActiveAt(now time.Time) bool {
	return l.ExpiresAt.IsZero() || now.Before(l.ExpiresAt)
}

// Mount describes the parameters needed to mount a snapshot. LowerDirs is
// ordered from the nearest parent to the oldest ancestor.
type Mount struct {
	Type      string   `json:"type"`
	Source    string   `json:"source,omitempty"`
	LowerDirs []string `json:"lowerDirs,omitempty"`
	UpperDir  string   `json:"upperDir,omitempty"`
	WorkDir   string   `json:"workDir,omitempty"`
	ReadOnly  bool     `json:"readOnly"`
	Options   []string `json:"options,omitempty"`
}

const (
	MountTypeOverlay = "overlay"
	MountTypeBind    = "bind"
)

// SnapshotOptions controls optional metadata attached while creating a
// snapshot.
type SnapshotOptions struct {
	LeaseID string
	Labels  map[string]string
}

// Option mutates SnapshotOptions.
type Option func(*SnapshotOptions)

// WithLease associates the new snapshot with an active lease.
func WithLease(leaseID string) Option {
	return func(opts *SnapshotOptions) {
		opts.LeaseID = leaseID
	}
}

// WithLabel attaches one metadata label to a new snapshot.
func WithLabel(name, value string) Option {
	return func(opts *SnapshotOptions) {
		if opts.Labels == nil {
			opts.Labels = make(map[string]string)
		}
		opts.Labels[name] = value
	}
}

// WithLabels attaches a copy of labels to a new snapshot.
func WithLabels(labels map[string]string) Option {
	return func(opts *SnapshotOptions) {
		if opts.Labels == nil {
			opts.Labels = make(map[string]string)
		}
		for name, value := range labels {
			opts.Labels[name] = value
		}
	}
}

type snapshotRecord struct {
	Snapshot
	parentID string
	seq      uint64
}

func copyLabels(labels map[string]string) map[string]string {
	if len(labels) == 0 {
		return nil
	}
	result := make(map[string]string, len(labels))
	for key, value := range labels {
		result[key] = value
	}
	return result
}

func cloneRecord(record *snapshotRecord) Snapshot {
	snapshot := record.Snapshot
	snapshot.Labels = copyLabels(record.Labels)
	return snapshot
}

func cloneLease(lease *Lease) Lease {
	cloned := *lease
	cloned.Labels = copyLabels(lease.Labels)
	return cloned
}

func applyOptions(options []Option) SnapshotOptions {
	var result SnapshotOptions
	for _, option := range options {
		if option != nil {
			option(&result)
		}
	}
	return result
}

func splitGCRefs(value string) []string {
	return strings.FieldsFunc(value, func(r rune) bool {
		return r == ',' || r == ';' || r == ' ' || r == '\t' || r == '\n' || r == '\r'
	})
}

func sortedSnapshotIDs(records map[string]*snapshotRecord) []string {
	ids := make([]string, 0, len(records))
	for id := range records {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool {
		left, right := records[ids[i]], records[ids[j]]
		if left.seq != right.seq {
			return left.seq < right.seq
		}
		return left.ID < right.ID
	})
	return ids
}

func invalidArgument(format string, args ...any) error {
	return fmt.Errorf("%w: %s", ErrInvalidArgument, fmt.Sprintf(format, args...))
}

func validateLabelNames(labels map[string]string) error {
	for name := range labels {
		if name == "" {
			return invalidArgument("label name must not be empty")
		}
	}
	return nil
}
