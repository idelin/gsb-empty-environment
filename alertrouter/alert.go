package alertrouter

import (
	"errors"
	"sort"
	"time"
)

// AlertStatus is the lifecycle state carried by an incoming alert.
type AlertStatus string

const (
	// StatusFiring means the underlying condition is currently active.
	StatusFiring AlertStatus = "firing"
	// StatusResolved means the underlying condition has recovered.
	StatusResolved AlertStatus = "resolved"
)

// SuppressionReason describes why an active alert is currently held back.
type SuppressionReason string

const (
	// SuppressionNone means the alert is eligible for notification.
	SuppressionNone SuppressionReason = ""
	// SuppressionInhibit means an ancestor resource is firing.
	SuppressionInhibit SuppressionReason = "inhibited"
	// SuppressionFlapping means the alert is inside its flapping hysteresis.
	SuppressionFlapping SuppressionReason = "flapping"
	// SuppressionSilence means a matching silence window is active.
	SuppressionSilence SuppressionReason = "silenced"
)

// Alert is a single alert instance pushed into the engine.
//
// Labels must include "alertname". ResourceID binds the alert to a topology
// resource so parent/child inhibition can be computed.
type Alert struct {
	// Fingerprint uniquely identifies an alert instance (same labels/resource
	// across repeated status updates). Callers may derive it with
	// Fingerprint.
	Fingerprint string
	ResourceID  string
	Status      AlertStatus
	Labels      map[string]string
	Annotations map[string]string
	StartsAt    time.Time
	EndsAt      time.Time
}

// AlertName returns the "alertname" label, or "" when absent.
func (a Alert) AlertName() string {
	if a.Labels == nil {
		return ""
	}
	return a.Labels["alertname"]
}

// Validate checks the minimum fields required to route an alert.
func (a Alert) Validate() error {
	if a.Fingerprint == "" {
		return errors.New("alertrouter: alert fingerprint is required")
	}
	if a.ResourceID == "" {
		return errors.New("alertrouter: alert resource id is required")
	}
	if a.Status != StatusFiring && a.Status != StatusResolved {
		return errors.New("alertrouter: alert status must be firing or resolved")
	}
	if a.AlertName() == "" {
		return errors.New("alertrouter: alertname label is required")
	}
	if a.StartsAt.IsZero() {
		return errors.New("alertrouter: StartsAt is required")
	}
	return nil
}

// cloneLabels returns a defensive copy, never nil.
func cloneLabels(in map[string]string) map[string]string {
	out := make(map[string]string, len(in))
	for k, v := range in {
		out[k] = v
	}
	return out
}

// NotificationKind distinguishes fresh firings from recoveries.
type NotificationKind string

const (
	// NotifyFiring is emitted for a firing alert becoming visible, including
	// back-filled notifications when a suppression lifts.
	NotifyFiring NotificationKind = "firing"
	// NotifyResolved is emitted for a recovered, previously notified alert.
	NotifyResolved NotificationKind = "resolved"
)

// Notification is a single delivery handed to a Notifier.
type Notification struct {
	Kind      NotificationKind
	GroupKey  string
	Alerts    []Alert
	EventTime time.Time
	// Flush indicates the notifications came from a grouped window flush
	// rather than an immediate release (silence/inhibit/flap end).
	Flush bool
}

// Notifier receives emitted notifications. Implementations must be safe for
// concurrent use when the engine is driven from multiple goroutines.
type Notifier interface {
	Notify(Notification)
}

// NotifierFunc adapts a plain function into a Notifier.
type NotifierFunc func(Notification)

// Notify implements Notifier.
func (f NotifierFunc) Notify(n Notification) { f(n) }

// RecorderNotifier stores every notification in memory. It is safe for
// concurrent use and convenient for tests and for building fan-out pipelines.
type RecorderNotifier struct {
	items []Notification
}

// Notify implements Notifier.
func (r *RecorderNotifier) Notify(n Notification) {
	r.items = append(r.items, n)
}

// Notifications returns a copy of everything recorded so far.
func (r *RecorderNotifier) Notifications() []Notification {
	out := make([]Notification, len(r.items))
	copy(out, r.items)
	return out
}

// Reset drops all recorded notifications.
func (r *RecorderNotifier) Reset() {
	r.items = nil
}

// CountByKind returns the number of notifications of each kind.
func (r *RecorderNotifier) CountByKind() (firing, resolved int) {
	for _, n := range r.items {
		if n.Kind == NotifyFiring {
			firing += len(n.Alerts)
		} else {
			resolved += len(n.Alerts)
		}
	}
	return firing, resolved
}

// EventType enumerates state transitions exposed for observability. These are
// never used to make routing decisions; they only describe what happened.
type EventType string

const (
	// EventInhibited fires when an alert becomes topology inhibited.
	EventInhibited EventType = "inhibited"
	// EventInhibitReleased fires when topology inhibition lifts while the
	// alert is still active.
	EventInhibitReleased EventType = "inhibit_released"
	// EventFlapping fires when the flip rate crosses the high threshold.
	EventFlapping EventType = "flapping_started"
	// EventFlapRecovered fires when the flip rate falls below the low
	// threshold while the flap hysteresis was active.
	EventFlapRecovered EventType = "flapping_recovered"
	// EventSilenced fires when a matching silence starts hiding an alert.
	EventSilenced EventType = "silenced"
	// EventSilenceReleased fires when silence coverage ends while active.
	EventSilenceReleased EventType = "silence_released"
	// EventDelivered fires whenever the engine emits a notification.
	EventDelivered EventType = "delivered"
)

// Event is a structured routing observation.
type Event struct {
	Type        EventType
	Fingerprint string
	ResourceID  string
	SilenceID   string
	At          time.Time
}

// Fingerprint builds a stable, deterministic fingerprint from the resource id
// and the sorted label set. Callers may instead supply their own ids.
func Fingerprint(resourceID string, labels map[string]string) string {
	keys := make([]string, 0, len(labels))
	for k := range labels {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	var b []byte
	b = append(b, resourceID...)
	b = append(b, '|')
	for _, k := range keys {
		b = append(b, k...)
		b = append(b, '=')
		b = append(b, labels[k]...)
		b = append(b, ',')
	}
	return string(b)
}
