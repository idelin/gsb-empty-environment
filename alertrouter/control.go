package alertrouter

import (
	"sort"
	"time"
)

// AddSilence registers a label-matched silence window. Adding a silence
// immediately re-evaluates every active alert, so matching alerts become
// silenced without waiting for the next alert to arrive.
func (e *Engine) AddSilence(silence Silence) error {
	compiled, err := compileSilence(silence)
	if err != nil {
		return err
	}

	e.mu.Lock()
	defer e.mu.Unlock()
	e.silences[silence.ID] = compiled
	e.reconcileAll(e.now())
	return nil
}

// DeleteSilence removes a silence. It reports whether a silence with that id
// existed. Removing a silence immediately re-evaluates active alerts and
// back-fills notifications for alerts that are still firing.
func (e *Engine) DeleteSilence(id string) bool {
	e.mu.Lock()
	defer e.mu.Unlock()
	if _, ok := e.silences[id]; !ok {
		return false
	}
	delete(e.silences, id)
	e.reconcileAll(e.now())
	return true
}

// Tick advances the engine using its configured clock. It must be called
// periodically (for example once per second) so that silence expiries,
// flapping cool-down and aggregation window flushes happen even when no new
// alerts arrive.
func (e *Engine) Tick() {
	e.TickAt(e.now())
}

// TickAt advances the engine at an explicit timestamp.
func (e *Engine) TickAt(now time.Time) {
	e.mu.Lock()
	defer e.mu.Unlock()

	e.expireSilences(now)
	e.decayFlaps(now)
	e.reconcileAll(now)
	e.flushDueGroups(now)
}

// expireSilences drops silences whose window has ended. The subsequent
// reconcileAll handles release events and back-fills.
func (e *Engine) expireSilences(now time.Time) {
	for id, s := range e.silences {
		if !s.silence.EndsAt.IsZero() && !now.Before(s.silence.EndsAt) {
			delete(e.silences, id)
		}
	}
}

// decayFlaps lets every detector age without new observations.
func (e *Engine) decayFlaps(now time.Time) {
	for _, state := range e.states {
		if !state.active {
			continue
		}
		outcome := state.flap.Decay(now)
		if outcome.Started && !state.flapping {
			e.recordEvent(Event{Type: EventFlapping, Fingerprint: state.alert.Fingerprint,
				ResourceID: state.alert.ResourceID, At: now})
		}
		if outcome.Recovered && state.flapping {
			e.recordEvent(Event{Type: EventFlapRecovered, Fingerprint: state.alert.Fingerprint,
				ResourceID: state.alert.ResourceID, At: now})
		}
		state.flapping = outcome.Flapping
	}
}

// reconcileAll re-evaluates every active alert in a deterministic order so
// that externally triggered changes (silence edits, flap cool-down) take
// effect uniformly.
func (e *Engine) reconcileAll(now time.Time) {
	fps := make([]string, 0, len(e.states))
	for fp, state := range e.states {
		if state.active {
			fps = append(fps, fp)
		}
	}
	sort.Strings(fps)
	for _, fp := range fps {
		e.reconcile(e.states[fp], now)
	}
}

// AlertSnapshot is a read-only view of one routed alert instance.
type AlertSnapshot struct {
	Fingerprint    string
	ResourceID     string
	Status         AlertStatus
	Active         bool
	Suppressed     SuppressionReason
	Flapping       bool
	FlapRate       float64
	Notified       bool
	LastNotifiedAt time.Time
	GroupKey       string
	Labels         map[string]string
}

func (s *alertState) snapshot() AlertSnapshot {
	return AlertSnapshot{
		Fingerprint:    s.alert.Fingerprint,
		ResourceID:     s.alert.ResourceID,
		Status:         s.lastStatus,
		Active:         s.active,
		Suppressed:     s.suppressed,
		Flapping:       s.flapping,
		FlapRate:       s.flap.Rate(),
		Notified:       s.notified,
		LastNotifiedAt: s.lastNotifiedAt,
		GroupKey:       s.groupKey,
		Labels:         cloneLabels(s.alert.Labels),
	}
}

// Alert returns the current state of one alert fingerprint. The boolean is
// false when the fingerprint is unknown.
func (e *Engine) Alert(fingerprint string) (AlertSnapshot, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	state, ok := e.states[fingerprint]
	if !ok {
		return AlertSnapshot{}, false
	}
	return state.snapshot(), true
}

// ActiveAlerts returns snapshots of all alerts whose underlying condition is
// still firing, including suppressed and flapping ones.
func (e *Engine) ActiveAlerts() []AlertSnapshot {
	e.mu.Lock()
	defer e.mu.Unlock()
	fps := make([]string, 0, len(e.states))
	for fp, state := range e.states {
		if state.active {
			fps = append(fps, fp)
		}
	}
	sort.Strings(fps)
	out := make([]AlertSnapshot, 0, len(fps))
	for _, fp := range fps {
		out = append(out, e.states[fp].snapshot())
	}
	return out
}

// VisibleAlerts returns snapshots of active alerts that are currently
// eligible for notification (no inhibition, silence or flap suppression).
func (e *Engine) VisibleAlerts() []AlertSnapshot {
	active := e.ActiveAlerts()
	out := make([]AlertSnapshot, 0, len(active))
	for _, snap := range active {
		if snap.Suppressed == SuppressionNone {
			out = append(out, snap)
		}
	}
	return out
}

// Events returns a copy of the routing event log. Events are mainly intended
// for tests, dashboards and audit trails.
func (e *Engine) Events() []Event {
	e.mu.Lock()
	defer e.mu.Unlock()
	out := make([]Event, len(e.events))
	copy(out, e.events)
	return out
}

// PendingGroups returns the group keys currently holding unflushed alerts.
func (e *Engine) PendingGroups() []string {
	e.mu.Lock()
	defer e.mu.Unlock()
	keys := make([]string, 0, len(e.groups))
	for key, group := range e.groups {
		if len(group.fingerprints) > 0 {
			keys = append(keys, key)
		}
	}
	sort.Strings(keys)
	return keys
}
