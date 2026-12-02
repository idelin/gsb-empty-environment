package alertrouter

import (
	"errors"
	"fmt"
	"sort"
	"strings"
	"sync"
	"time"
)

// Default grouping and flapping parameters.
const (
	DefaultGroupWait     = 30 * time.Second
	DefaultGroupInterval = 5 * time.Minute
	DefaultFlapWindow    = 10 * time.Minute
	DefaultFlapLowRate   = 2.0
	DefaultFlapHighRate  = 5.0
	// NoGrouping disables aggregation windows: every visible firing is
	// delivered immediately. Assign it to Config.GroupWait explicitly.
	NoGrouping time.Duration = -1
)

// FlapDetectorFactory builds one detector per alert fingerprint. Returning a
// fresh detector per call keeps per-instance state isolated.
type FlapDetectorFactory func() (FlapDetector, error)

// Config configures a new Engine.
type Config struct {
	Topology *Topology
	Notifier Notifier
	// GroupBy defines the label names that form aggregation groups.
	// Defaults to ["alertname"] when empty.
	GroupBy []string
	// GroupWait is how long a new group waits before its first flush.
	GroupWait time.Duration
	// GroupInterval is the minimum gap between repeated flushes of a group
	// that keeps receiving new alerts.
	GroupInterval time.Duration
	// FlapFactory builds the per-alert flapping detector. Defaults to a
	// sliding-window detector with DefaultFlap* parameters.
	FlapFactory FlapDetectorFactory
	// Now overrides the clock, mainly for deterministic tests. When nil the
	// wall clock is used.
	Now func() time.Time
}

// alertState is the engine-side bookkeeping for one alert fingerprint.
type alertState struct {
	alert          Alert
	active         bool
	initialized    bool
	lastStatus     AlertStatus
	suppressed     SuppressionReason
	notified       bool
	lastNotifiedAt time.Time
	flap           FlapDetector
	flapping       bool
	groupKey       string
}

// pendingGroup holds alerts waiting for their aggregation window to flush.
type pendingGroup struct {
	key          string
	fingerprints map[string]struct{}
	firstSeen    time.Time
	lastFlush    time.Time
}

// Engine is the routing engine. It is safe for concurrent use.
type Engine struct {
	mu          sync.Mutex
	topology    *Topology
	notifier    Notifier
	groupBy     []string
	groupWait   time.Duration
	groupInt    time.Duration
	flapFactory FlapDetectorFactory
	now         func() time.Time

	states   map[string]*alertState
	silences map[string]storedSilence
	groups   map[string]*pendingGroup
	events   []Event
}

// NewEngine validates the configuration and builds a ready engine.
func NewEngine(cfg Config) (*Engine, error) {
	if cfg.Topology == nil {
		return nil, errors.New("alertrouter: topology is required")
	}
	if err := cfg.Topology.Validate(); err != nil {
		return nil, err
	}
	if cfg.Notifier == nil {
		return nil, errors.New("alertrouter: notifier is required")
	}
	groupBy := cfg.GroupBy
	if len(groupBy) == 0 {
		groupBy = []string{"alertname"}
	}
	groupWait := cfg.GroupWait
	if groupWait == 0 {
		groupWait = DefaultGroupWait
	} else if groupWait < 0 {
		groupWait = NoGrouping
	}
	groupInt := cfg.GroupInterval
	if groupInt == 0 {
		groupInt = DefaultGroupInterval
	}
	factory := cfg.FlapFactory
	if factory == nil {
		factory = func() (FlapDetector, error) {
			return NewWindowFlapDetector(DefaultFlapWindow, DefaultFlapLowRate, DefaultFlapHighRate)
		}
	}
	now := cfg.Now
	if now == nil {
		now = time.Now
	}
	return &Engine{
		topology:    cfg.Topology,
		notifier:    cfg.Notifier,
		groupBy:     groupBy,
		groupWait:   groupWait,
		groupInt:    groupInt,
		flapFactory: factory,
		now:         now,
		states:      make(map[string]*alertState),
		silences:    make(map[string]storedSilence),
		groups:      make(map[string]*pendingGroup),
	}, nil
}

// Process ingests one alert using the engine clock.
func (e *Engine) Process(alert Alert) error {
	return e.ProcessAt(alert, e.now())
}

// ProcessAt ingests one alert at an explicit timestamp. Explicit timestamps
// make window and hysteresis behavior fully deterministic.
func (e *Engine) ProcessAt(alert Alert, now time.Time) error {
	if err := alert.Validate(); err != nil {
		return err
	}
	if !e.topology.HasResource(alert.ResourceID) {
		return fmt.Errorf("%w: %s", ErrUnknownResource, alert.ResourceID)
	}

	e.mu.Lock()
	defer e.mu.Unlock()

	state, exists := e.states[alert.Fingerprint]
	if !exists {
		detector, err := e.flapFactory()
		if err != nil {
			return err
		}
		state = &alertState{
			alert: alert,
			flap:  detector,
		}
		e.states[alert.Fingerprint] = state
	}

	// Defensive copies so later caller mutations cannot corrupt engine state.
	alert.Labels = cloneLabels(alert.Labels)
	if alert.Annotations != nil {
		alert.Annotations = cloneLabels(alert.Annotations)
	}
	state.alert = alert
	state.groupKey = e.groupKey(alert.Labels)

	flipped := exists && state.lastStatus != "" && state.lastStatus != alert.Status
	state.lastStatus = alert.Status

	outcome := state.flap.Observe(alert.Status, flipped, now)
	if outcome.Started && !state.flapping {
		e.recordEvent(Event{Type: EventFlapping, Fingerprint: alert.Fingerprint,
			ResourceID: alert.ResourceID, At: now})
	}
	if outcome.Recovered && state.flapping {
		e.recordEvent(Event{Type: EventFlapRecovered, Fingerprint: alert.Fingerprint,
			ResourceID: alert.ResourceID, At: now})
	}
	state.flapping = outcome.Flapping

	if alert.Status == StatusResolved {
		e.handleResolved(state, now)
		// A recovery can lift inhibition off downstream alerts.
		e.reconcileAll(now)
		return nil
	}

	state.active = true
	// Global re-evaluation so a parent arriving after its children (the
	// common out-of-order storm pattern) immediately suppresses them.
	e.reconcileAll(now)
	return nil
}

// handleResolved retires an alert. A resolution that was previously visible
// is delivered immediately even if it lands inside an aggregation window.
func (e *Engine) handleResolved(state *alertState, now time.Time) {
	wasActive := state.active
	wasSuppressed := state.suppressed != SuppressionNone

	state.active = false
	state.flapping = false
	e.removeFromGroup(state)

	if wasActive && state.notified && !wasSuppressed {
		e.deliver(Notification{
			Kind:      NotifyResolved,
			GroupKey:  state.groupKey,
			Alerts:    []Alert{state.alert},
			EventTime: now,
		}, now)
	}
	state.suppressed = SuppressionNone
}

// reconcile evaluates the full suppression decision for one active alert and
// applies the side effects (events, grouping, immediate release).
func (e *Engine) reconcile(state *alertState, now time.Time) {
	previous := state.suppressed
	wasInitialized := state.initialized
	reason := SuppressionNone

	switch {
	case state.flapping:
		reason = SuppressionFlapping
	case e.matchingSilence(state.alert.Labels, now) != "":
		reason = SuppressionSilence
	case e.hasFiringAncestor(state.alert.ResourceID):
		reason = SuppressionInhibit
	}
	state.suppressed = reason
	state.initialized = true

	fp := state.alert.Fingerprint

	if reason != previous {
		switch reason {
		case SuppressionInhibit:
			e.recordEvent(Event{Type: EventInhibited, Fingerprint: fp,
				ResourceID: state.alert.ResourceID, At: now})
		case SuppressionSilence:
			e.recordEvent(Event{Type: EventSilenced, Fingerprint: fp,
				ResourceID: state.alert.ResourceID,
				SilenceID:  e.matchingSilence(state.alert.Labels, now), At: now})
		case SuppressionNone:
			if !wasInitialized {
				break
			}
			switch previous {
			case SuppressionInhibit:
				e.recordEvent(Event{Type: EventInhibitReleased, Fingerprint: fp,
					ResourceID: state.alert.ResourceID, At: now})
			case SuppressionSilence:
				e.recordEvent(Event{Type: EventSilenceReleased, Fingerprint: fp,
					ResourceID: state.alert.ResourceID, At: now})
			case SuppressionFlapping:
				e.recordEvent(Event{Type: EventFlapRecovered, Fingerprint: fp,
					ResourceID: state.alert.ResourceID, At: now})
			}
		}
	}

	if reason != SuppressionNone {
		// Suppressed alerts must not occupy aggregation windows.
		e.removeFromGroup(state)
		return
	}

	// A visible alert emerging from any suppression is announced
	// immediately: re-notification for previously announced alerts and
	// first notification for alerts born while hidden. This is the
	// zero-miss back-fill guarantee required for storm recovery. A
	// brand-new state (never evaluated before) is not a suppression lift.
	if wasInitialized && previous != SuppressionNone {
		e.deliver(Notification{
			Kind:      NotifyFiring,
			GroupKey:  state.groupKey,
			Alerts:    []Alert{state.alert},
			EventTime: now,
		}, now)
		return
	}

	// Brand-new visible alerts go through the aggregation window.
	if state.notified {
		return
	}
	if e.groupWait <= 0 {
		e.deliver(Notification{
			Kind:      NotifyFiring,
			GroupKey:  state.groupKey,
			Alerts:    []Alert{state.alert},
			EventTime: now,
		}, now)
		return
	}
	e.enqueue(state, now)
}

// hasFiringAncestor reports whether any transitive upstream resource carries
// an active firing alert. Flapping alerts still count as firing: the physical
// fault is present even though their own notifications are folded.
func (e *Engine) hasFiringAncestor(resourceID string) bool {
	for _, ancestor := range e.topology.Ancestors(resourceID) {
		for _, state := range e.states {
			if state.active && state.alert.ResourceID == ancestor {
				return true
			}
		}
	}
	return false
}

// matchingSilence returns the id of an active silence covering the labels, or
// "" when none matches. Deterministic id ordering keeps results stable.
func (e *Engine) matchingSilence(labels map[string]string, now time.Time) string {
	ids := make([]string, 0, len(e.silences))
	for id := range e.silences {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	for _, id := range ids {
		s := e.silences[id]
		if s.activeAt(now) && s.matches(labels) {
			return id
		}
	}
	return ""
}

func (e *Engine) enqueue(state *alertState, now time.Time) {
	group, ok := e.groups[state.groupKey]
	if !ok {
		group = &pendingGroup{
			key:          state.groupKey,
			fingerprints: make(map[string]struct{}),
			firstSeen:    now,
		}
		e.groups[state.groupKey] = group
	}
	group.fingerprints[state.alert.Fingerprint] = struct{}{}
}

func (e *Engine) removeFromGroup(state *alertState) {
	group, ok := e.groups[state.groupKey]
	if !ok {
		return
	}
	delete(group.fingerprints, state.alert.Fingerprint)
	if len(group.fingerprints) == 0 {
		delete(e.groups, state.groupKey)
	}
}

// flushDueGroups emits aggregation windows whose wait/interval has elapsed.
func (e *Engine) flushDueGroups(now time.Time) {
	keys := make([]string, 0, len(e.groups))
	for key := range e.groups {
		keys = append(keys, key)
	}
	sort.Strings(keys)

	for _, key := range keys {
		group, ok := e.groups[key]
		if !ok {
			continue
		}
		dueAt := group.firstSeen.Add(e.groupWait)
		if !group.lastFlush.IsZero() {
			dueAt = group.lastFlush.Add(e.groupInt)
		}
		if now.Before(dueAt) {
			continue
		}

		// Only currently visible, unannounced alerts are sent; stale
		// fingerprints are pruned at the same time.
		fps := make([]string, 0, len(group.fingerprints))
		for fp := range group.fingerprints {
			fps = append(fps, fp)
		}
		sort.Strings(fps)
		alerts := make([]Alert, 0, len(fps))
		for _, fp := range fps {
			state := e.states[fp]
			if state == nil || !state.active || state.suppressed != SuppressionNone || state.notified {
				delete(group.fingerprints, fp)
				continue
			}
			alerts = append(alerts, state.alert)
		}

		if len(group.fingerprints) == 0 {
			delete(e.groups, key)
		} else {
			group.lastFlush = now
		}
		if len(alerts) == 0 {
			continue
		}
		e.deliver(Notification{
			Kind:      NotifyFiring,
			GroupKey:  key,
			Alerts:    alerts,
			EventTime: now,
			Flush:     true,
		}, now)
	}
}

func (e *Engine) deliver(n Notification, now time.Time) {
	// Deterministic ordering inside one notification.
	sort.Slice(n.Alerts, func(i, j int) bool {
		return n.Alerts[i].Fingerprint < n.Alerts[j].Fingerprint
	})
	e.notifier.Notify(n)
	for _, alert := range n.Alerts {
		if state, ok := e.states[alert.Fingerprint]; ok && n.Kind == NotifyFiring {
			state.notified = true
			state.lastNotifiedAt = now
		}
	}
	e.recordEvent(Event{Type: EventDelivered, At: now})
}

func (e *Engine) groupKey(labels map[string]string) string {
	parts := make([]string, 0, len(e.groupBy))
	for _, name := range e.groupBy {
		parts = append(parts, name+"="+labels[name])
	}
	return strings.Join(parts, ",")
}

func (e *Engine) recordEvent(ev Event) {
	e.events = append(e.events, ev)
}
