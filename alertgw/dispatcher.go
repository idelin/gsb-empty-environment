package alertgw

import (
	"context"
	"maps"
	"sort"
	"strings"
	"sync"
	"time"
)

// GroupID identifies an aggregation group as (receiver, group_key).
type GroupID struct {
	Receiver string
	GroupKey string
}

// String renders the group identity for logs and ordering.
func (g GroupID) String() string { return g.Receiver + "|" + g.GroupKey }

// Target is one routing result of ingesting an alert.
type Target struct {
	Route    *Route
	Path     string
	Receiver string
	GroupKey string
	Config   EffectiveConfig
}

// DeliveryError records a failed notifier attempt.
type DeliveryError struct {
	At     time.Time
	Group  GroupID
	Reason Reason
	Err    error
}

// Stats is a point-in-time counters snapshot.
type Stats struct {
	Groups           int
	ActiveGroups     int
	Notifications    int64
	FailedDeliveries int64
}

// GroupView is an exported read-only snapshot of one group's state, used by
// simulations and observability tooling.
type GroupView struct {
	ID          GroupID
	Path        string
	CreatedAt   time.Time
	LastSentAt  time.Time
	NextWakeAt  time.Time
	Reason      Reason
	Closed      bool
	Sends       int
	AlertCount  int
	FiringCount int
	AllResolved bool
	AlertStates map[string]Status
}

type wakeMode int

const (
	modeInitial wakeMode = iota
	modeChange
	modeRepeat
)

func (m wakeMode) reason() Reason {
	switch m {
	case modeChange:
		return ReasonUpdate
	case modeRepeat:
		return ReasonRepeat
	default:
		return ReasonInitial
	}
}

type groupState struct {
	id         GroupID
	cfg        EffectiveConfig
	alerts     map[string]Alert
	pending    []Change
	createdAt  time.Time
	lastSentAt time.Time
	wakeAt     time.Time
	mode       wakeMode
	closed     bool
	sends      int
}

// Dispatcher routes alerts through a Route tree and drives the per-group
// aggregation state machine with an injectable Clock. All methods are safe
// for concurrent use.
type Dispatcher struct {
	clock     Clock
	root      *Route
	notifier  Notifier
	urgent    func(Alert) bool
	muteCheck func(GroupID, time.Time) bool
	mutePoll  time.Duration
	retry     time.Duration

	mu          sync.Mutex
	groups      map[GroupID]*groupState
	seq         int64
	delivered   int64
	failed      int64
	deliveryErr []DeliveryError
}

// Option configures a Dispatcher.
type Option func(*Dispatcher)

// WithUrgentDetector overrides the predicate used to decide whether an
// alert (and therefore its batch) is urgent and bypasses mute intervals.
func WithUrgentDetector(fn func(Alert) bool) Option {
	return func(d *Dispatcher) {
		if fn != nil {
			d.urgent = fn
		}
	}
}

// WithMuteChecker installs a programmatic, dynamic mute predicate in
// addition to route MuteIntervals. It receives the group identity and the
// evaluation time.
func WithMuteChecker(fn func(GroupID, time.Time) bool) Option {
	return func(d *Dispatcher) { d.muteCheck = fn }
}

// WithMutePollInterval sets the re-check interval used when a programmatic
// mute checker reports muted without a known deactivation boundary.
func WithMutePollInterval(d time.Duration) Option {
	return func(disp *Dispatcher) {
		if d > 0 {
			disp.mutePoll = d
		}
	}
}

// WithRetryInterval sets the delay before a failed notification is retried.
func WithRetryInterval(d time.Duration) Option {
	return func(disp *Dispatcher) {
		if d > 0 {
			disp.retry = d
		}
	}
}

// DefaultUrgent reports whether an alert carries an urgent severity label.
func DefaultUrgent(a Alert) bool {
	switch strings.ToLower(strings.TrimSpace(a.Labels["severity"])) {
	case "critical", "emergency", "fatal", "page", "p0":
		return true
	default:
		return false
	}
}

// NewDispatcher builds a Dispatcher for root. The root tree's parent
// pointers are bound so inheritance resolves even for struct-literal
// trees. A nil clock uses SystemClock; a nil notifier drops notifications.
func NewDispatcher(root *Route, clock Clock, notifier Notifier, opts ...Option) *Dispatcher {
	if root == nil {
		panic("alertgw: NewDispatcher requires a non-nil root route")
	}
	root.BindParents()
	if clock == nil {
		clock = SystemClock{}
	}
	if notifier == nil {
		notifier = FuncNotifier(func(context.Context, Notification) error { return nil })
	}
	d := &Dispatcher{
		clock:    clock,
		root:     root,
		notifier: notifier,
		urgent:   DefaultUrgent,
		mutePoll: time.Second,
		retry:    time.Second,
		groups:   make(map[GroupID]*groupState),
	}
	for _, opt := range opts {
		opt(d)
	}
	return d
}

// Ingest normalizes and routes an alert through the tree, upserts it into
// every matched (receiver, group_key) group and arms the appropriate
// timers. It returns the routing targets in DFS order.
func (d *Dispatcher) Ingest(alert Alert) []Target {
	d.mu.Lock()
	defer d.mu.Unlock()

	now := d.clock.Now()
	alert = normalizeAlert(alert, now)
	routes := d.root.Match(alert.Labels)
	targets := make([]Target, 0, len(routes))

	for _, rt := range routes {
		cfg := rt.Effective()
		gid := GroupID{
			Receiver: cfg.Receiver,
			GroupKey: GroupKey(cfg.GroupBy, alert.Labels),
		}
		group := d.groupLocked(gid, cfg)
		group.ingest(alert, now)
		targets = append(targets, Target{
			Route:    rt,
			Path:     cfg.Path,
			Receiver: gid.Receiver,
			GroupKey: gid.GroupKey,
			Config:   cfg,
		})
	}
	return targets
}

func (d *Dispatcher) groupLocked(id GroupID, cfg EffectiveConfig) *groupState {
	g, ok := d.groups[id]
	if !ok {
		g = &groupState{
			id:     id,
			cfg:    cfg,
			alerts: make(map[string]Alert),
		}
		d.groups[id] = g
	}
	return g
}

// ingest applies one alert state to the group and updates scheduling. The
// caller holds d.mu.
func (g *groupState) ingest(alert Alert, now time.Time) {
	old, exists := g.alerts[alert.Fingerprint]
	g.alerts[alert.Fingerprint] = alert

	if g.closed {
		// The previous cycle ended with a delivered all-resolved batch.
		// Only a new firing state starts a fresh group_wait cycle; resolved
		// bookkeeping updates are absorbed into the retained snapshot.
		if !alert.IsResolved() {
			g.closed = false
			g.createdAt = now
			g.lastSentAt = time.Time{}
			g.mode = modeInitial
			g.wakeAt = now.Add(g.cfg.GroupWait)
			g.pending = []Change{{
				Fingerprint: alert.Fingerprint, Kind: ChangeAdded, At: now, Alert: alert,
			}}
		}
		return
	}

	var kind ChangeKind
	if !exists {
		kind = ChangeAdded
	} else {
		kind = transitionKind(old, alert)
		if kind == "" {
			// Duplicate push with no state change: never re-arm timers.
			return
		}
	}
	g.pending = append(g.pending, Change{
		Fingerprint: alert.Fingerprint, Kind: kind, At: now, Alert: alert,
	})

	if g.createdAt.IsZero() {
		g.createdAt = now
		g.mode = modeInitial
		g.wakeAt = now.Add(g.cfg.GroupWait)
	}

	if g.lastSentAt.IsZero() {
		// Inside the initial group_wait window: the deadline is anchored to
		// the first alert and all transitions are batched.
		return
	}

	// Steady state: the first change after a flush opens a group_interval
	// aggregation window; later changes within it merge without extending.
	if g.mode != modeChange {
		g.mode = modeChange
		g.wakeAt = now.Add(g.cfg.GroupInterval)
	}
}

func transitionKind(old, cur Alert) ChangeKind {
	oldResolved := old.IsResolved()
	curResolved := cur.IsResolved()
	if oldResolved != curResolved {
		if curResolved {
			return ChangeResolved
		}
		return ChangeAdded
	}
	if old.Status != cur.Status ||
		!old.StartsAt.Equal(cur.StartsAt) ||
		!old.EndsAt.Equal(cur.EndsAt) ||
		!maps.Equal(old.Labels, cur.Labels) ||
		!maps.Equal(old.Annotations, cur.Annotations) {
		return ChangeUpdated
	}
	return ""
}

// Tick evaluates all groups at the dispatcher clock's current time.
func (d *Dispatcher) Tick(ctx context.Context) []Notification {
	return d.TickAt(ctx, d.clock.Now())
}

// TickAt evaluates all groups as if the current time were now. It returns
// the notifications successfully delivered during this call.
func (d *Dispatcher) TickAt(ctx context.Context, now time.Time) []Notification {
	d.mu.Lock()

	due := make([]*groupState, 0)
	for _, g := range d.groups {
		if g.closed || g.wakeAt.IsZero() || now.Before(g.wakeAt) {
			continue
		}
		due = append(due, g)
	}
	sort.Slice(due, func(i, j int) bool { return due[i].id.String() < due[j].id.String() })

	sent := make([]Notification, 0)
	for _, g := range due {
		n := d.buildNotificationLocked(g, now)

		if d.isMutedLocked(g.id, g.cfg.MuteIntervals, now) && !n.Urgent {
			// Postpone without losing any state or pending changes.
			resume := EarliestMuteEnd(g.cfg.MuteIntervals, now)
			if resume.IsZero() {
				resume = now.Add(d.mutePoll)
			}
			g.wakeAt = resume
			continue
		}

		n.Seq = d.seq + 1
		if err := d.notifier.Notify(ctx, n); err != nil {
			d.failed++
			d.deliveryErr = append(d.deliveryErr, DeliveryError{
				At: now, Group: g.id, Reason: n.Reason, Err: err,
			})
			g.wakeAt = now.Add(d.retry)
			continue
		}

		d.commitLocked(g, n, now)
		d.delivered++
		d.seq++
		sent = append(sent, n)
	}

	d.mu.Unlock()
	return sent
}

func (d *Dispatcher) buildNotificationLocked(g *groupState, now time.Time) Notification {
	fingerprints := make([]string, 0, len(g.alerts))
	for fp := range g.alerts {
		fingerprints = append(fingerprints, fp)
	}
	sort.Strings(fingerprints)

	alerts := make([]Alert, 0, len(fingerprints))
	firing := 0
	urgent := false
	for _, fp := range fingerprints {
		a := g.alerts[fp]
		alerts = append(alerts, a)
		if !a.IsResolved() {
			firing++
		}
		if d.urgent != nil && d.urgent(a) {
			urgent = true
		}
	}

	changes := make([]Change, len(g.pending))
	copy(changes, g.pending)

	return Notification{
		At:          now,
		Receiver:    g.id.Receiver,
		GroupKey:    g.id.GroupKey,
		GroupID:     g.id,
		RoutePath:   g.cfg.Path,
		Reason:      g.mode.reason(),
		Urgent:      urgent,
		AllResolved: len(alerts) > 0 && firing == 0,
		FiringCount: firing,
		Alerts:      alerts,
		Changes:     changes,
	}
}

func (d *Dispatcher) isMutedLocked(id GroupID, intervals []MuteInterval, now time.Time) bool {
	if d.muteCheck != nil && d.muteCheck(id, now) {
		return true
	}
	for _, mi := range intervals {
		if mi.ActiveAt(now) {
			return true
		}
	}
	return false
}

func (d *Dispatcher) commitLocked(g *groupState, n Notification, now time.Time) {
	g.lastSentAt = now
	g.pending = nil
	g.sends++
	if n.AllResolved {
		// Final recovery batch delivered: drain the group so resolved
		// state never turns into a repeat storm.
		g.closed = true
		g.wakeAt = time.Time{}
		g.mode = modeInitial
		return
	}
	g.mode = modeRepeat
	g.wakeAt = now.Add(g.cfg.RepeatInterval)
}

// Run drives Tick on a fixed interval until ctx is canceled. It is intended
// for the system clock; simulations should call Tick/TickAt with a
// VirtualClock directly.
func (d *Dispatcher) Run(ctx context.Context, interval time.Duration) error {
	if interval <= 0 {
		interval = time.Second
	}
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-ticker.C:
			d.Tick(ctx)
		}
	}
}

// Stats returns counters and group counts.
func (d *Dispatcher) Stats() Stats {
	d.mu.Lock()
	defer d.mu.Unlock()
	active := 0
	for _, g := range d.groups {
		if !g.closed {
			active++
		}
	}
	return Stats{
		Groups:           len(d.groups),
		ActiveGroups:     active,
		Notifications:    d.delivered,
		FailedDeliveries: d.failed,
	}
}

// DeliveryErrors returns a copy of recorded failed delivery attempts.
func (d *Dispatcher) DeliveryErrors() []DeliveryError {
	d.mu.Lock()
	defer d.mu.Unlock()
	out := make([]DeliveryError, len(d.deliveryErr))
	copy(out, d.deliveryErr)
	return out
}

// GroupViews returns sorted read-only snapshots of all groups.
func (d *Dispatcher) GroupViews() []GroupView {
	d.mu.Lock()
	defer d.mu.Unlock()
	views := make([]GroupView, 0, len(d.groups))
	for _, g := range d.groups {
		states := make(map[string]Status, len(g.alerts))
		firing := 0
		for fp, a := range g.alerts {
			if a.IsResolved() {
				states[fp] = StatusResolved
			} else {
				states[fp] = StatusFiring
				firing++
			}
		}
		reason := Reason("")
		if !g.closed {
			reason = g.mode.reason()
		}
		views = append(views, GroupView{
			ID:          g.id,
			Path:        g.cfg.Path,
			CreatedAt:   g.createdAt,
			LastSentAt:  g.lastSentAt,
			NextWakeAt:  g.wakeAt,
			Reason:      reason,
			Closed:      g.closed,
			Sends:       g.sends,
			AlertCount:  len(g.alerts),
			FiringCount: firing,
			AllResolved: len(g.alerts) > 0 && firing == 0,
			AlertStates: states,
		})
	}
	sort.Slice(views, func(i, j int) bool { return views[i].ID.String() < views[j].ID.String() })
	return views
}
