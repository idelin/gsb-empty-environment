package alua

import (
	"context"
	"errors"
	"fmt"
	"sort"
	"sync"
	"time"
)

// Manager is the ALUA multipath state machine and ordered retry queue.
//
// A Manager owns a set of Paths (each bound to a target port group), applies
// the strict Optimized > Non-Optimized hierarchy, damps probe flapping, and
// coordinates STPG failover cycles with ordered replay of unacknowledged
// in-flight requests.
//
// All methods except Backend calls are safe for concurrent use. The zero value
// is not usable; construct one with New.
type Manager struct {
	cfg     Config
	backend Backend
	clock   Clock

	mu     sync.Mutex
	closed bool

	paths     map[string]*Path
	pathOrder []string
	dampers   map[string]*Dampener

	queue  []*ioRequest
	active map[uint64]*ioRequest

	seqCounter uint64
	idCounter  uint64

	fo *failoverOp

	// ALUA transition grace bookkeeping (keyed by path ID).
	transientSince map[string]time.Time
	lastStable     map[string]State
	graceTimer     *time.Timer
	graceWake      time.Time

	stats  Stats
	events chan Event
}

// failoverOp is a coalesced STPG switch cycle. At most one is active at a
// time; all failures during it join the same replay barrier.
type failoverOp struct {
	reason      string
	failedPGID  int
	hasFailedPG bool
	targetPGID  int
	startedAt   time.Time
	done        chan struct{}
}

type routeMode int

const (
	routeOK routeMode = iota
	routeWaitTransient
	routeNeedSTPG
	routeNoRoute
)

// New creates a Manager driven by backend with the given configuration.
func New(cfg Config, backend Backend) *Manager {
	cfg = cfg.withDefaults()
	return &Manager{
		cfg:            cfg,
		backend:        backend,
		clock:          cfg.Clock,
		paths:          make(map[string]*Path),
		dampers:        make(map[string]*Dampener),
		active:         make(map[uint64]*ioRequest),
		events:         make(chan Event, 1024),
		transientSince: make(map[string]time.Time),
		lastStable:     make(map[string]State),
	}
}

// Events returns the buffered event channel. Events are observational only;
// synchronization should use Stats or Backend hooks.
func (m *Manager) Events() <-chan Event { return m.events }

// Stats returns a consistent snapshot of counters and queue depths.
func (m *Manager) Stats() Stats {
	m.mu.Lock()
	defer m.mu.Unlock()
	s := m.stats
	s.QueueDepth = len(m.queue)
	s.ActiveDepth = len(m.active)
	return s
}

// Close marks the manager closed. Any queued requests are not force-failed;
// callers should cancel their contexts. New Submit calls return ErrClosed.
func (m *Manager) Close() error {
	m.mu.Lock()
	m.closed = true
	m.stopGraceTimerLocked()
	m.mu.Unlock()
	return nil
}

// AddPath registers a redundant host path to an ALUA port group.
func (m *Manager) AddPath(pc PathConfig) error {
	if pc.ID == "" {
		return fmt.Errorf("%w: path id is empty", ErrInvalidRequest)
	}
	if pc.State == StateUnknown {
		pc.State = StateOptimized
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.closed {
		return ErrClosed
	}
	if _, exists := m.paths[pc.ID]; exists {
		return fmt.Errorf("%w: duplicate path %q", ErrInvalidRequest, pc.ID)
	}
	p := &Path{
		ID:        pc.ID,
		PGID:      pc.PGID,
		State:     pc.State,
		Preferred: pc.Preferred,
		LinkUp:    true,
	}
	m.paths[pc.ID] = p
	m.pathOrder = append(m.pathOrder, pc.ID)
	m.dampers[pc.ID] = NewDampener(m.cfg.Damp)
	m.noteStateLocked(p, pc.State)
	m.emitLocked(Event{Type: EventPathHealth, PathID: pc.ID, PGID: pc.PGID, State: pc.State, Reason: "path-added"})
	return nil
}

// RemovePath unregisters a path. In-flight requests on it will fail and be
// retried via the normal machinery.
func (m *Manager) RemovePath(id string) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	if _, ok := m.paths[id]; !ok {
		return ErrNoPath
	}
	delete(m.paths, id)
	delete(m.dampers, id)
	for i, pid := range m.pathOrder {
		if pid == id {
			m.pathOrder = append(m.pathOrder[:i], m.pathOrder[i+1:]...)
			break
		}
	}
	m.pumpLocked()
	return nil
}

// GetPath returns a copy of the runtime path state.
func (m *Manager) GetPath(id string) (Path, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	p, ok := m.paths[id]
	if !ok {
		return Path{}, false
	}
	return *p, true
}

// UpdateALUAStates applies reported ALUA states keyed by target port group.
// It is the intake for asynchronous ALUA state-change notifications and
// periodic REPORT TARGET PORT GROUPS refreshes. State changes wake the
// scheduler (this is how Transitioning groups converge and failback lands).
func (m *Manager) UpdateALUAStates(states map[int]State) {
	if len(states) == 0 {
		return
	}
	m.mu.Lock()
	for pgid, state := range states {
		for _, id := range m.pathOrder {
			p := m.paths[id]
			if p.PGID != pgid || p.State == state {
				continue
			}
			old := p.State
			p.State = state
			m.noteStateLocked(p, state)
			m.emitLocked(Event{Type: EventStateChange, PathID: id, PGID: pgid, State: state,
				Reason: fmt.Sprintf("%s -> %s", old, state)})
		}
	}
	m.pumpLocked()
	m.mu.Unlock()
}

// ReportProbeResult feeds one probe/link observation for a path into the
// flap dampener. A nil error means the probe succeeded. It is the event-driven
// intake for prober callbacks and link events.
func (m *Manager) ReportProbeResult(pathID string, probeErr error) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	p, ok := m.paths[pathID]
	if !ok {
		return ErrNoPath
	}
	d := m.dampers[pathID]
	now := m.clock.Now()
	var result DampResult
	if probeErr == nil {
		result = d.Observe(true, now)
	} else {
		result = d.Observe(false, now)
	}
	previousUp := p.LinkUp
	p.LinkUp = result.Usable
	if result.Changed {
		if result.Usable {
			m.stats.PathRecoveries++
		} else {
			m.stats.PathDowns++
		}
		m.emitLocked(Event{Type: EventPathHealth, PathID: pathID, PGID: p.PGID, State: p.State,
			Reason: map[bool]string{true: "link-recovered", false: "link-down-damped"}[result.Usable]})
	}
	if result.QuarantineEntered {
		m.stats.Quarantines++
		m.emitLocked(Event{Type: EventQuarantine, PathID: pathID, PGID: p.PGID,
			Reason: "flap-limit-reached"})
	}
	if previousUp != p.LinkUp {
		m.pumpLocked()
	}
	return nil
}

// ProbePath runs one Backend probe for a path and feeds the result into the
// dampener.
func (m *Manager) ProbePath(ctx context.Context, pathID string) error {
	if err := m.backend.Probe(ctx, pathID); err != nil {
		_ = m.ReportProbeResult(pathID, err)
		return err
	}
	_ = m.ReportProbeResult(pathID, nil)
	return nil
}

// ProbeAll probes every registered path.
func (m *Manager) ProbeAll(ctx context.Context) {
	m.mu.Lock()
	ids := append([]string(nil), m.pathOrder...)
	m.mu.Unlock()
	for _, id := range ids {
		if ctx.Err() != nil {
			return
		}
		_ = m.ProbePath(ctx, id)
	}
}

// RunProbeLoop runs ProbeAll immediately and then at interval until ctx is
// canceled. It is intended to be started in a goroutine.
func (m *Manager) RunProbeLoop(ctx context.Context, interval time.Duration) {
	if interval <= 0 {
		interval = time.Second
	}
	m.ProbeAll(ctx)
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
			m.ProbeAll(ctx)
		}
	}
}

// Select performs the priority hierarchy routing decision without sending
// I/O. It is useful for diagnostics and for drivers that want to inspect the
// chosen path before submitting.
func (m *Manager) Select() Decision {
	m.mu.Lock()
	defer m.mu.Unlock()
	p, tier, _, reason := m.choosePathLocked()
	d := Decision{Tier: tier, Reason: reason}
	if p != nil {
		d.OK = true
		d.PathID = p.ID
		d.PGID = p.PGID
	}
	return d
}

// Submit enqueues req and blocks until it completes (or the caller context /
// Config.QueueTimeout expires). Overlapping requests are dispatched in strict
// submission order per LBA conflict set; non-overlapping requests run
// concurrently. Failed in-flight requests are replayed after a coalesced
// STPG failover cycle.
func (m *Manager) Submit(parent context.Context, req *Request) (*Result, error) {
	if req == nil {
		return nil, fmt.Errorf("%w: nil request", ErrInvalidRequest)
	}
	if req.Op != OpRead && req.Op != OpWrite {
		return nil, fmt.Errorf("%w: unsupported op %d", ErrInvalidRequest, req.Op)
	}
	if req.Length <= 0 {
		return nil, fmt.Errorf("%w: Length must be positive", ErrInvalidRequest)
	}

	var ctx context.Context
	var cancel context.CancelFunc
	if m.cfg.QueueTimeout > 0 {
		ctx, cancel = context.WithTimeout(parent, m.cfg.QueueTimeout)
	} else {
		ctx, cancel = context.WithCancel(parent)
	}
	defer cancel()

	ir := &ioRequest{req: req, ctx: ctx, done: make(chan struct{})}

	m.mu.Lock()
	if m.closed {
		m.mu.Unlock()
		return nil, ErrClosed
	}
	if req.ID == 0 {
		m.idCounter++
		req.ID = m.idCounter
	}
	ir.seq = m.seqCounter
	m.seqCounter++
	m.queue = append(m.queue, ir)
	m.stats.Submitted++
	m.emitLocked(Event{Type: EventQueued, RequestID: req.ID, Reason: req.Op.String()})
	m.pumpLocked()
	m.mu.Unlock()

	select {
	case <-ir.done:
	case <-ctx.Done():
		m.cancelWaiting(ir, ctx.Err())
	}

	// Terminal fields are written under m.mu before ir.done is closed (or by
	// cancelWaiting, which closes done after setting them). Receiving from
	// ir.done establishes the happens-before edge, so the fields can be read
	// without reacquiring the lock.
	return ir.result, ir.err
}

// cancelWaiting terminates a request whose Submit context expired while it
// was still queued or running.
func (m *Manager) cancelWaiting(ir *ioRequest, cause error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if ir.finished {
		return
	}
	ir.finished = true
	if errors.Is(cause, context.DeadlineExceeded) {
		ir.err = fmt.Errorf("%w after %s", ErrQueueTimeout, m.cfg.QueueTimeout)
		m.stats.Timeouts++
		m.emitLocked(Event{Type: EventQueueTimeout, RequestID: ir.req.ID, Reason: cause.Error()})
	} else {
		ir.err = cause
		m.stats.Failed++
		m.emitLocked(Event{Type: EventFailed, RequestID: ir.req.ID, Err: cause})
	}
	m.removeRequestLocked(ir)
	close(ir.done)
	m.pumpLocked()
}

// pumpLocked dispatches every currently eligible request. The caller must
// hold m.mu. It restarts its scan after each dispatch because queue/active
// membership changes.
func (m *Manager) pumpLocked() {
	if m.closed || m.fo != nil {
		// Failover barrier: wait for the STPG cycle to converge and replay
		// unacknowledged requests in sequence.
		return
	}
	for {
		dispatched := false
		for i := 0; i < len(m.queue); i++ {
			ir := m.queue[i]
			if !m.eligibleLocked(ir) {
				continue
			}
			path, tier, mode, reason := m.choosePathLocked()
			switch mode {
			case routeNeedSTPG:
				m.stopGraceTimerLocked()
				m.startFailoverLocked("", "no-routable-path:"+reason)
				return
			case routeWaitTransient, routeNoRoute:
				if mode == routeWaitTransient && !m.graceWake.IsZero() {
					m.armGraceTimerLocked(m.graceWake)
				}
				return
			}
			m.stopGraceTimerLocked()

			m.queue = append(m.queue[:i], m.queue[i+1:]...)
			ir.pathID = path.ID
			ir.pgid = path.PGID
			ir.tier = tier
			ir.req.Attempt = ir.attempts + 1
			m.active[ir.seq] = ir
			m.stats.Dispatched++
			if tier == TierOptimized {
				m.stats.RouteOptimized++
			} else {
				m.stats.RouteNonOptimized++
			}
			m.emitLocked(Event{Type: EventRoute, RequestID: ir.req.ID, PathID: path.ID,
				PGID: path.PGID, Tier: tier, Reason: reason})
			m.emitLocked(Event{Type: EventDispatch, RequestID: ir.req.ID, PathID: path.ID,
				PGID: path.PGID, Attempt: ir.req.Attempt})
			go m.runRequest(ir)
			dispatched = true
			break
		}
		if !dispatched {
			return
		}
	}
}

// choosePathLocked implements the strict priority hierarchy.
func (m *Manager) choosePathLocked() (*Path, RouteTier, routeMode, string) {
	var optimized, nonOptimized, transient, standby []*Path
	for _, id := range m.pathOrder {
		p := m.paths[id]
		if p == nil || !p.LinkUp {
			continue
		}
		switch p.State {
		case StateOptimized:
			optimized = append(optimized, p)
		case StateNonOptimized:
			nonOptimized = append(nonOptimized, p)
		case StateStandby:
			standby = append(standby, p)
		case StateTransitioning, StateUnavailable, StateUnknown:
			transient = append(transient, p)
		}
	}

	if len(optimized) > 0 {
		return m.pickBestLocked(optimized), TierOptimized, routeOK, ReasonOptimized
	}
	if len(nonOptimized) > 0 {
		// An Optimized-tier group may only be briefly Transitioning after an
		// ALUA UA/state change. Wait out the short convergence grace before
		// demoting to the Non-Optimized tier.
		if pending, wakeAt := m.optimizedGracePendingLocked(); pending {
			m.graceWake = wakeAt
			return nil, TierNone, routeWaitTransient, ReasonTransitioning
		}
		m.graceWake = time.Time{}
		// Every Optimized path is unusable (down, quarantined, or reporting a
		// non-optimized state); the active Non-Optimized tier is the fallback.
		return m.pickBestLocked(nonOptimized), TierNonOptimized, routeOK, ReasonNonOptimized
	}
	if len(transient) > 0 {
		m.graceWake = time.Time{}
		// UA / Transitioning: queue briefly and let convergence/STPG resolve
		// the state instead of declaring permanent failure.
		return nil, TierNone, routeWaitTransient, ReasonTransitioning
	}
	if len(standby) > 0 {
		m.graceWake = time.Time{}
		// Standby is never used for normal I/O; promote via explicit STPG.
		return nil, TierNone, routeNeedSTPG, ReasonStandby
	}
	m.graceWake = time.Time{}
	return nil, TierNone, routeNoRoute, ReasonNoPath
}

// noteStateLocked maintains the last stable ALUA state and the timestamp at
// which a path entered a transient (Transitioning/Unavailable) state.
func (m *Manager) noteStateLocked(p *Path, state State) {
	switch state {
	case StateOptimized, StateNonOptimized, StateStandby:
		m.lastStable[p.ID] = state
		delete(m.transientSince, p.ID)
	case StateTransitioning, StateUnavailable:
		if _, ok := m.transientSince[p.ID]; !ok {
			m.transientSince[p.ID] = m.clock.Now()
		}
	}
}

// optimizedGracePendingLocked reports whether an Optimized-history path is
// inside its TransitionGrace window. It returns the earliest deadline at
// which the grace expires.
func (m *Manager) optimizedGracePendingLocked() (bool, time.Time) {
	if m.cfg.TransitionGrace <= 0 {
		return false, time.Time{}
	}
	now := m.clock.Now()
	var deadline time.Time
	for _, id := range m.pathOrder {
		p := m.paths[id]
		if p == nil || !p.LinkUp {
			continue
		}
		if p.State != StateTransitioning && p.State != StateUnavailable {
			continue
		}
		if m.lastStable[id] != StateOptimized {
			continue
		}
		since := m.transientSince[id]
		if since.IsZero() {
			since = now
			m.transientSince[id] = since
		}
		wakeAt := since.Add(m.cfg.TransitionGrace)
		if now.Before(wakeAt) {
			if deadline.IsZero() || wakeAt.Before(deadline) {
				deadline = wakeAt
			}
		}
	}
	if deadline.IsZero() {
		return false, time.Time{}
	}
	return true, deadline
}

// armGraceTimerLocked schedules a pump re-evaluation at the grace deadline.
func (m *Manager) armGraceTimerLocked(wakeAt time.Time) {
	m.stopGraceTimerLocked()
	wait := time.Until(wakeAt)
	if wait <= 0 {
		return
	}
	m.graceTimer = time.AfterFunc(wait, m.onGraceTimerFired)
}

func (m *Manager) stopGraceTimerLocked() {
	if m.graceTimer != nil {
		m.graceTimer.Stop()
		m.graceTimer = nil
	}
	m.graceWake = time.Time{}
}

func (m *Manager) onGraceTimerFired() {
	m.mu.Lock()
	m.graceTimer = nil
	m.pumpLocked()
	m.mu.Unlock()
}

// pickBestLocked selects among equally ranked paths using preferred flag,
// fewest active requests, then stable ID order.
func (m *Manager) pickBestLocked(candidates []*Path) *Path {
	sort.SliceStable(candidates, func(i, j int) bool {
		a, b := candidates[i], candidates[j]
		if a.Preferred != b.Preferred {
			return a.Preferred
		}
		if ia, ib := m.activeOnPathLocked(a.ID), m.activeOnPathLocked(b.ID); ia != ib {
			return ia < ib
		}
		return a.ID < b.ID
	})
	return candidates[0]
}

func (m *Manager) activeOnPathLocked(pathID string) int {
	count := 0
	for _, ir := range m.active {
		if ir.pathID == pathID {
			count++
		}
	}
	return count
}

// runRequest executes one dispatch attempt and handles completion or retry.
func (m *Manager) runRequest(ir *ioRequest) {
	out, dispatchErr := m.backend.Dispatch(ir.ctx, ir.pathID, ir.req)

	m.mu.Lock()
	defer m.mu.Unlock()
	if ir.finished {
		// Submit timed out / was canceled and already terminalized the request.
		return
	}
	ir.attempts++
	ir.req.Attempt = ir.attempts
	delete(m.active, ir.seq)

	if dispatchErr == nil {
		result := &Result{
			RequestID: ir.req.ID,
			PathID:    ir.pathID,
			PGID:      ir.pgid,
			Tier:      ir.tier,
			Attempts:  ir.attempts,
		}
		if out != nil {
			result.Data = out.Data
			if result.PGID == 0 && out.PGID != 0 {
				result.PGID = out.PGID
			}
		}
		ir.result = result
		ir.err = nil
		ir.finished = true
		m.stats.Completed++
		m.emitLocked(Event{Type: EventCompleted, RequestID: ir.req.ID, PathID: ir.pathID,
			PGID: ir.pgid, Attempt: ir.attempts})
		close(ir.done)
		m.pumpLocked()
		return
	}

	class := Classify(dispatchErr)
	m.stats.Retries++
	m.emitLocked(Event{Type: EventRetry, RequestID: ir.req.ID, PathID: ir.pathID,
		PGID: ir.pgid, Attempt: ir.attempts, Reason: class.String(), Err: dispatchErr})

	if class == ClassCanceled {
		ir.finished = true
		ir.err = dispatchErr
		m.stats.Failed++
		m.emitLocked(Event{Type: EventFailed, RequestID: ir.req.ID, PathID: ir.pathID, Err: dispatchErr})
		close(ir.done)
		m.pumpLocked()
		return
	}

	if class == ClassFatal {
		// A permanent check condition / unknown error is the request's own
		// failure (bad LBA, media error, ...): terminate immediately rather
		// than requeueing or damping the otherwise-healthy path.
		ir.finished = true
		ir.err = dispatchErr
		m.stats.Failed++
		m.emitLocked(Event{Type: EventFailed, RequestID: ir.req.ID, PathID: ir.pathID,
			Reason: class.String(), Err: dispatchErr})
		close(ir.done)
		m.pumpLocked()
		return
	}

	if ir.attempts >= m.cfg.MaxAttempts {
		ir.finished = true
		ir.err = fmt.Errorf("%w after %d attempts: %v", ErrRetryExhausted, ir.attempts, dispatchErr)
		m.stats.Failed++
		m.emitLocked(Event{Type: EventFailed, RequestID: ir.req.ID, PathID: ir.pathID, Err: ir.err})
		close(ir.done)
		m.pumpLocked()
		return
	}

	// Feed the fault into the path dampener so repeated I/O failures also
	// accelerate link-down detection.
	m.notePathFaultLocked(ir.pathID)

	// Requeue with the original sequence: overlapping successors stay behind.
	m.insertQueueSortedLocked(ir)

	if class.TriggersFailover() && m.fo == nil && !m.closed {
		m.startFailoverLocked(ir.pathID, "io-"+class.String())
	}
	m.pumpLocked()
}

// notePathFaultLocked records one dispatch fault against the path dampener.
func (m *Manager) notePathFaultLocked(pathID string) {
	p, ok := m.paths[pathID]
	if !ok {
		return
	}
	d := m.dampers[pathID]
	result := d.Observe(false, m.clock.Now())
	p.LinkUp = result.Usable
	if result.Changed && !result.Usable {
		m.stats.PathDowns++
		m.emitLocked(Event{Type: EventPathHealth, PathID: pathID, PGID: p.PGID,
			Reason: "link-down-after-io-fault"})
	}
	if result.QuarantineEntered {
		m.stats.Quarantines++
		m.emitLocked(Event{Type: EventQuarantine, PathID: pathID, PGID: p.PGID,
			Reason: "flap-limit-reached"})
	}
}

// startFailoverLocked creates the single coalesced STPG cycle.
func (m *Manager) startFailoverLocked(failedPathID, reason string) {
	if m.fo != nil || m.closed {
		return
	}
	fo := &failoverOp{reason: reason, startedAt: m.clock.Now(), done: make(chan struct{})}
	if p := m.paths[failedPathID]; p != nil {
		fo.failedPGID = p.PGID
		fo.hasFailedPG = true
	}
	fo.targetPGID = m.selectSTPGTargetLocked(fo)
	m.fo = fo
	m.stats.FailoverCycles++
	m.emitLocked(Event{Type: EventFailover, PGID: fo.targetPGID, Reason: reason})
	go m.runFailover(fo)
}

// selectSTPGTargetLocked picks the port group to promote. We fail away from the
// failed request's group and prefer an active Non-Optimized peer over a
// Standby peer; ties break on Preferred and PGID.
func (m *Manager) selectSTPGTargetLocked(fo *failoverOp) int {
	type groupInfo struct {
		pg        int
		best      State
		preferred bool
	}
	groups := make(map[int]*groupInfo)
	for _, id := range m.pathOrder {
		p := m.paths[id]
		g, ok := groups[p.PGID]
		if !ok {
			g = &groupInfo{pg: p.PGID, best: StateUnknown}
			groups[p.PGID] = g
		}
		if p.Preferred {
			g.preferred = true
		}
		if stateRank(p.State) < stateRank(g.best) {
			g.best = p.State
		}
	}

	candidates := make([]*groupInfo, 0, len(groups))
	for _, g := range groups {
		if fo.hasFailedPG && g.pg == fo.failedPGID {
			continue
		}
		if g.best == StateOptimized {
			continue
		}
		candidates = append(candidates, g)
	}
	if len(candidates) == 0 {
		for _, g := range groups {
			if fo.hasFailedPG && g.pg == fo.failedPGID {
				continue
			}
			candidates = append(candidates, g)
		}
	}
	if len(candidates) == 0 {
		if fo.hasFailedPG {
			return fo.failedPGID
		}
		for pg := range groups {
			return pg
		}
		return -1
	}
	sort.Slice(candidates, func(i, j int) bool {
		ri, rj := stateRank(candidates[i].best), stateRank(candidates[j].best)
		if ri != rj {
			return ri < rj
		}
		if candidates[i].preferred != candidates[j].preferred {
			return candidates[i].preferred
		}
		return candidates[i].pg < candidates[j].pg
	})
	return candidates[0].pg
}

// stateRank orders ALUA states for STPG target selection: active
// Non-Optimized is the easiest promotion target, then Standby, then
// Transitioning/Unavailable. Optimized ranks as already serving.
func stateRank(s State) int {
	switch s {
	case StateOptimized:
		return -1
	case StateNonOptimized:
		return 0
	case StateStandby:
		return 1
	case StateTransitioning:
		return 2
	case StateUnavailable:
		return 3
	default:
		return 4
	}
}

// runFailover performs the explicit STPG switch, waits for ALUA convergence,
// then releases the replay barrier.
func (m *Manager) runFailover(fo *failoverOp) {
	err := m.issueSTPGAndWait(context.Background(), fo.targetPGID, StateOptimized)

	m.mu.Lock()
	m.fo = nil
	close(fo.done)
	m.emitLocked(Event{Type: EventFailover, PGID: fo.targetPGID, Reason: fo.reason, Err: err})
	m.pumpLocked()
	m.mu.Unlock()
}

// issueSTPGAndWait sends STPG with bounded retries and polls port-group states
// until the hierarchy has a routable path or the switch timeout elapses.
func (m *Manager) issueSTPGAndWait(parent context.Context, pgID int, want State) error {
	ctx, cancel := context.WithTimeout(parent, m.cfg.SwitchTimeout)
	defer cancel()

	if err := m.stpgWithRetry(ctx, pgID, want); err != nil {
		return err
	}

	ticker := time.NewTicker(m.cfg.STPGPollInterval)
	defer ticker.Stop()
	for {
		states, err := m.backend.States(ctx)
		if err == nil {
			m.applyStates(states)
		}
		if m.routeAvailableNow() {
			return nil
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-ticker.C:
		}
	}
}

func (m *Manager) stpgWithRetry(ctx context.Context, pgID int, want State) error {
	var lastErr error
	for attempt := 0; attempt < 3; attempt++ {
		if err := ctx.Err(); err != nil {
			return err
		}
		m.mu.Lock()
		m.stats.STPGCalls++
		m.emitLocked(Event{Type: EventSTPG, PGID: pgID, State: want, Attempt: attempt + 1})
		m.mu.Unlock()

		err := m.backend.STPG(ctx, pgID, want)
		if err == nil {
			return nil
		}
		lastErr = err
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-time.After(20 * time.Millisecond):
		}
	}
	return fmt.Errorf("%w: pg=%d: %v", ErrSTPGFailed, pgID, lastErr)
}

// applyStates merges a backend state snapshot into path runtime state.
func (m *Manager) applyStates(states map[int]State) {
	m.mu.Lock()
	defer m.mu.Unlock()
	for pgid, state := range states {
		for _, id := range m.pathOrder {
			p := m.paths[id]
			if p.PGID != pgid || p.State == state {
				continue
			}
			old := p.State
			p.State = state
			m.noteStateLocked(p, state)
			m.emitLocked(Event{Type: EventStateChange, PathID: id, PGID: pgid, State: state,
				Reason: fmt.Sprintf("%s -> %s", old, state)})
		}
	}
}

func (m *Manager) routeAvailableNow() bool {
	m.mu.Lock()
	defer m.mu.Unlock()
	_, _, mode, _ := m.choosePathLocked()
	return mode == routeOK
}

// Failback explicitly requests STPG on the preferred port group (the normal
// owner controller) and waits for it to become Optimized. Routing itself
// already failbacks automatically whenever the preferred group reports
// Optimized; this API is for drivers that want to actively restore ownership.
func (m *Manager) Failback(ctx context.Context) error {
	m.mu.Lock()
	target := -1
	for _, id := range m.pathOrder {
		p := m.paths[id]
		if p.Preferred && p.LinkUp {
			target = p.PGID
			break
		}
	}
	if target < 0 {
		for _, id := range m.pathOrder {
			if p := m.paths[id]; p.LinkUp {
				target = p.PGID
				break
			}
		}
	}
	m.mu.Unlock()
	if target < 0 {
		return ErrNoPath
	}
	if err := m.issueSTPGAndWait(ctx, target, StateOptimized); err != nil {
		return err
	}
	m.mu.Lock()
	m.pumpLocked()
	m.mu.Unlock()
	return nil
}

// emitLocked delivers an event to the buffered channel without blocking the
// state machine. The caller must hold m.mu.
func (m *Manager) emitLocked(ev Event) {
	if ev.Time.IsZero() {
		ev.Time = m.clock.Now()
	}
	select {
	case m.events <- ev:
	default:
		m.stats.EventDropped++
	}
}
