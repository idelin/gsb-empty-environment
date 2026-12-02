package alertgw

import (
	"context"
	"sync"
	"time"
)

// Reason explains why a notification was emitted.
type Reason string

const (
	// ReasonInitial is the first batched notification of a group after group_wait.
	ReasonInitial Reason = "initial"
	// ReasonUpdate is an incremental notification after group_interval.
	ReasonUpdate Reason = "update"
	// ReasonRepeat is a periodic repeat after repeat_interval.
	ReasonRepeat Reason = "repeat"
)

// ChangeKind classifies a state transition observed inside a group.
type ChangeKind string

const (
	// ChangeAdded is a new fingerprint entering the group (or a resolved
	// fingerprint re-firing).
	ChangeAdded ChangeKind = "added"
	// ChangeResolved is a firing alert transitioning to resolved.
	ChangeResolved ChangeKind = "resolved"
	// ChangeUpdated is a non-status update (labels/annotations/timestamps).
	ChangeUpdated ChangeKind = "updated"
)

// Change is one recorded alert transition since the previous flush.
type Change struct {
	Fingerprint string
	Kind        ChangeKind
	At          time.Time
	Alert       Alert
}

// Notification is one delivered batch for a (receiver, group_key) group.
type Notification struct {
	// Seq is the globally increasing delivery sequence, assigned on success.
	Seq int64
	// At is the virtual/wall time at which the notification was sent.
	At time.Time
	// Receiver and GroupKey identify the destination group.
	Receiver string
	GroupKey string
	GroupID  GroupID
	// RoutePath is the matched route chain for observability.
	RoutePath string
	// Reason is the trigger that released the batch.
	Reason Reason
	// Urgent reports whether the batch contains an urgent alert; urgent
	// batches bypass active mute intervals.
	Urgent bool
	// AllResolved reports that every alert in the snapshot is resolved.
	AllResolved bool
	// FiringCount is the number of firing alerts in the snapshot.
	FiringCount int
	// Alerts is the deterministic fingerprint-sorted group snapshot.
	Alerts []Alert
	// Changes is the ordered transition audit trail since the last flush.
	Changes []Change
}

// Notifier delivers a notification to a receiver. Implementations must be
// safe for concurrent use if the Dispatcher is driven concurrently.
type Notifier interface {
	Notify(ctx context.Context, notification Notification) error
}

// FuncNotifier adapts a function to the Notifier interface.
type FuncNotifier func(ctx context.Context, notification Notification) error

// Notify implements Notifier.
func (f FuncNotifier) Notify(ctx context.Context, notification Notification) error {
	return f(ctx, notification)
}

// RecordingNotifier stores every delivered notification and is the primary
// verification sink for tests and simulations.
type RecordingNotifier struct {
	mu   sync.Mutex
	note []Notification
}

// NewRecordingNotifier creates an empty RecordingNotifier.
func NewRecordingNotifier() *RecordingNotifier {
	return &RecordingNotifier{}
}

// Notify appends the notification.
func (r *RecordingNotifier) Notify(_ context.Context, n Notification) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.note = append(r.note, n)
	return nil
}

// Notifications returns a defensive copy of all recorded notifications in
// delivery order.
func (r *RecordingNotifier) Notifications() []Notification {
	r.mu.Lock()
	defer r.mu.Unlock()
	out := make([]Notification, len(r.note))
	copy(out, r.note)
	return out
}

// Count returns the number of recorded notifications.
func (r *RecordingNotifier) Count() int {
	r.mu.Lock()
	defer r.mu.Unlock()
	return len(r.note)
}

// Reset drops all recorded notifications.
func (r *RecordingNotifier) Reset() {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.note = nil
}

// ByGroup returns notifications for the given receiver and group key, in
// delivery order.
func (r *RecordingNotifier) ByGroup(receiver, groupKey string) []Notification {
	all := r.Notifications()
	var out []Notification
	for _, n := range all {
		if n.Receiver == receiver && n.GroupKey == groupKey {
			out = append(out, n)
		}
	}
	return out
}
