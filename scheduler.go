package apf

import (
	"fmt"
	"sort"
	"sync"
	"time"
)

// Handle is a handle to one admitted request. The handle remains valid for
// the lifetime of the Scheduler and its Info snapshot reflects current state.
type Handle struct {
	s  *Scheduler
	id uint64
}

// ID returns the scheduler-assigned numeric request id.
func (h *Handle) ID() uint64 { return h.id }

// Info returns a point-in-time snapshot of the request.
func (h *Handle) Info() HandleInfo {
	h.s.mu.Lock()
	defer h.s.mu.Unlock()
	info, _ := h.s.infoLocked(h.id)
	return info
}

// Scheduler is the APF classification + sharded SBFQ + borrowing engine. It is
// driven by an explicit virtual clock and is safe for concurrent use.
type Scheduler struct {
	mu sync.Mutex

	cfg        Config
	classifier *Classifier
	levels     map[string]*levelState
	levelOrder []string
	reqs       map[uint64]*reqState

	nextID  uint64
	nextSeq uint64
	now     time.Duration

	stats        Stats
	events       []Event
	eventSink    func(Event)
	autoComplete bool
}

// NewScheduler validates the configuration and builds all level queue sets.
func NewScheduler(cfg Config) (*Scheduler, error) {
	levels := make(map[string]*levelState, len(cfg.Levels))
	order := make([]string, 0, len(cfg.Levels))
	seen := make(map[string]bool, len(cfg.Levels))
	for _, lc := range cfg.Levels {
		if lc.Name == "" {
			return nil, fmt.Errorf("%w: priority level name must not be empty", ErrInvalidConfig)
		}
		if seen[lc.Name] {
			return nil, fmt.Errorf("%w: duplicate priority level %q", ErrInvalidConfig, lc.Name)
		}
		seen[lc.Name] = true
		if lc.NominalSeats < 0 {
			return nil, fmt.Errorf("%w: level %q NominalSeats must be >= 0", ErrInvalidConfig, lc.Name)
		}
		if lc.LendablePercent < 0 || lc.LendablePercent > 100 {
			return nil, fmt.Errorf("%w: level %q LendablePercent must be in [0,100]", ErrInvalidConfig, lc.Name)
		}
		if lc.BorrowingLimitPercent < 0 {
			return nil, fmt.Errorf("%w: level %q BorrowingLimitPercent must be >= 0", ErrInvalidConfig, lc.Name)
		}
		qc := normalizeQueuing(lc.Queuing, lc.Name)
		lc.Queuing = qc
		sel, err := NewShardSelector(qc.Queues, qc.HandSize, qc.ShardSeed)
		if err != nil {
			return nil, err
		}
		lv := &levelState{
			cfg:     lc,
			sel:     sel,
			running: make(map[uint64]*reqState),
		}
		for i := 0; i < qc.Queues; i++ {
			lv.shards = append(lv.shards, &shard{index: i})
		}
		levels[lc.Name] = lv
		order = append(order, lc.Name)
	}

	classifier := NewClassifier(cfg.Schemas)
	for _, fs := range cfg.Schemas {
		if fs.Name == "" {
			return nil, fmt.Errorf("%w: FlowSchema name must not be empty", ErrInvalidConfig)
		}
		if !seen[fs.PriorityLevel] {
			return nil, fmt.Errorf("%w: FlowSchema %q references unknown PriorityLevel %q",
				ErrInvalidConfig, fs.Name, fs.PriorityLevel)
		}
	}
	if cfg.DefaultLevel != "" && !seen[cfg.DefaultLevel] {
		return nil, fmt.Errorf("%w: DefaultLevel %q is not configured", ErrInvalidConfig, cfg.DefaultLevel)
	}

	return &Scheduler{
		cfg:          cfg,
		classifier:   classifier,
		levels:       levels,
		levelOrder:   order,
		reqs:         make(map[uint64]*reqState),
		now:          cfg.StartTime,
		eventSink:    cfg.EventSink,
		autoComplete: !cfg.ManualCompletion,
	}, nil
}

// Now returns the current virtual clock.
func (s *Scheduler) Now() time.Duration {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.now
}

// Classify runs the FlowSchema classifier without enqueuing.
func (s *Scheduler) Classify(req Request) (Classification, bool) {
	fs, d, ok := s.classifier.Classify(req)
	if !ok {
		return Classification{}, false
	}
	return Classification{
		FlowSchemaName:    fs.Name,
		PriorityLevelName: fs.PriorityLevel,
		FlowDistinguisher: d,
	}, true
}

// HandFor returns the deterministic shuffle hand for a level/distinguisher.
// It is useful for tests and for gateway-side diagnostics.
func (s *Scheduler) HandFor(levelName, distinguisher string) ([]int, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	lv := s.levels[levelName]
	if lv == nil {
		return nil, fmt.Errorf("%w: priority level %q", ErrNotFound, levelName)
	}
	return lv.sel.HandFor(distinguisher), nil
}

// Enqueue classifies and queues a request without running a dispatch pass.
// Use Dispatch or Admit to start scheduling.
func (s *Scheduler) Enqueue(req Request) (*Handle, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.enqueueLocked(req)
}

// Admit is Enqueue followed by a dispatch pass: the request is classified,
// sharded and immediately scheduled whenever seats are available.
func (s *Scheduler) Admit(req Request) (*Handle, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	h, err := s.enqueueLocked(req)
	if err != nil {
		return nil, err
	}
	s.dispatchLocked()
	return h, nil
}

// Dispatch runs one scheduling pass across all levels and returns the number
// of requests started.
func (s *Scheduler) Dispatch() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.dispatchLocked()
}

// Advance moves the virtual clock forward by d, evicts timed-out waiters,
// completes requests whose estimated work has elapsed (unless manual
// completion is enabled) and runs a dispatch pass. Negative d is ignored.
func (s *Scheduler) Advance(d time.Duration) {
	if d < 0 {
		d = 0
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.now += d
	s.evictTimeoutsLocked()
	if s.autoComplete {
		s.completeDueLocked()
	}
	s.dispatchLocked()
}

// Complete manually completes a running request (used when
// Config.ManualCompletion is set or when the gateway knows the real work is
// done before the estimate elapses).
func (s *Scheduler) Complete(id uint64) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	r := s.reqs[id]
	if r == nil {
		return fmt.Errorf("%w: request %d", ErrNotFound, id)
	}
	if r.state != StateRunning {
		return nil
	}
	s.finishRequestLocked(r.owner, r, s.now)
	s.dispatchLocked()
	return nil
}

// Info returns a snapshot of one request.
func (s *Scheduler) Info(id uint64) (HandleInfo, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.infoLocked(id)
}

// Events returns a copy of the event log in emission order.
func (s *Scheduler) Events() []Event {
	s.mu.Lock()
	defer s.mu.Unlock()
	out := make([]Event, len(s.events))
	copy(out, s.events)
	return out
}

// Stats returns aggregate counters.
func (s *Scheduler) Stats() Stats {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.stats
}

// LevelInfo returns a snapshot of one priority level.
func (s *Scheduler) LevelInfo(name string) (LevelInfo, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	lv := s.levels[name]
	if lv == nil {
		return LevelInfo{}, false
	}
	return s.levelInfoLocked(lv), true
}

// Snapshot returns the full scheduler state.
func (s *Scheduler) Snapshot() Snapshot {
	s.mu.Lock()
	defer s.mu.Unlock()
	snap := Snapshot{Now: s.now, Stats: s.stats}
	for _, name := range s.levelOrder {
		snap.Levels = append(snap.Levels, s.levelInfoLocked(s.levels[name]))
	}
	snap.Events = make([]Event, len(s.events))
	copy(snap.Events, s.events)
	return snap
}

// RunUntilQuiescent advances the virtual clock in step increments until no
// request is waiting or running, or maxAdvance is exhausted. It is a test and
// simulation convenience.
func (s *Scheduler) RunUntilQuiescent(step, maxAdvance time.Duration) {
	elapsed := time.Duration(0)
	for elapsed < maxAdvance {
		snap := s.Snapshot()
		busy := false
		for _, lv := range snap.Levels {
			if lv.Waiting > 0 || lv.Running > 0 {
				busy = true
				break
			}
		}
		if !busy {
			return
		}
		s.Advance(step)
		elapsed += step
	}
}

// ---------------------------------------------------------------------------
// Admission and classification
// ---------------------------------------------------------------------------

func (s *Scheduler) enqueueLocked(req Request) (*Handle, error) {
	s.nextID++
	id := s.nextID

	cls, distinguisher, ok := s.classifier.Classify(req)
	var classification Classification
	if ok {
		classification = Classification{
			FlowSchemaName:    cls.Name,
			PriorityLevelName: cls.PriorityLevel,
			FlowDistinguisher: distinguisher,
		}
	} else if s.cfg.DefaultLevel != "" {
		classification = Classification{
			FlowSchemaName:    "(default)",
			PriorityLevelName: s.cfg.DefaultLevel,
			FlowDistinguisher: "",
		}
	} else {
		s.stats.RejectedNoSchema++
		s.emitLocked(Event{At: s.now, Kind: EventRejected, RequestID: id, Queue: -1,
			Detail: "no FlowSchema matched"})
		return nil, &AdmissionError{Reason: ReasonNoFlowSchema, Err: ErrNoFlowSchema}
	}

	lv := s.levels[classification.PriorityLevelName]
	if lv == nil {
		s.stats.RejectedNoSchema++
		return nil, &AdmissionError{
			Reason:        ReasonNoFlowSchema,
			Err:           fmt.Errorf("%w: level %q missing", ErrInvalidConfig, classification.PriorityLevelName),
			FlowSchema:    classification.FlowSchemaName,
			PriorityLevel: classification.PriorityLevelName,
		}
	}

	width, duration := deriveSeats(req, lv.cfg.Queuing)
	maxWidth := lv.cfg.NominalSeats + roundPercent(lv.cfg.NominalSeats, lv.cfg.BorrowingLimitPercent)
	if width > maxWidth {
		s.stats.RejectedOversize++
		s.emitLocked(Event{
			At: s.now, Kind: EventRejected, RequestID: id,
			Level: lv.cfg.Name, Schema: classification.FlowSchemaName,
			Distinguisher: classification.FlowDistinguisher, Queue: -1, Seats: width,
			Detail: fmt.Sprintf("width %d exceeds max feasible seats %d (nominal %d + BorrowingCL)",
				width, maxWidth, lv.cfg.NominalSeats),
		})
		return nil, &AdmissionError{
			Reason:        ReasonSeatOversize,
			Err:           ErrSeatWidthExceedsCapacity,
			FlowSchema:    classification.FlowSchemaName,
			PriorityLevel: lv.cfg.Name,
			Distinguisher: classification.FlowDistinguisher,
		}
	}
	hand := lv.sel.HandFor(classification.FlowDistinguisher)
	backlog := lv.backlogs()
	queueIdx := SelectLightest(hand, backlog)

	limit := lv.cfg.Queuing.QueueLengthLimit
	if len(lv.shards[queueIdx].waiting) >= limit {
		s.stats.RejectedQueueFull++
		s.emitLocked(Event{
			At: s.now, Kind: EventRejected, RequestID: id,
			Level: lv.cfg.Name, Schema: classification.FlowSchemaName,
			Distinguisher: classification.FlowDistinguisher, Queue: queueIdx,
			Detail: fmt.Sprintf("hand=%v lightest shard %d at limit %d", hand, queueIdx, limit),
		})
		return nil, &AdmissionError{
			Reason:        ReasonQueueFull,
			Err:           ErrQueueFull,
			FlowSchema:    classification.FlowSchemaName,
			PriorityLevel: lv.cfg.Name,
			Distinguisher: classification.FlowDistinguisher,
			QueueIndex:    queueIdx,
		}
	}

	s.nextSeq++
	r := &reqState{
		id:         id,
		extID:      req.ID,
		req:        req,
		owner:      lv,
		seq:        s.nextSeq,
		width:      width,
		duration:   duration,
		work:       int64(width) * int64(duration),
		state:      StateWaiting,
		queueIdx:   queueIdx,
		enqueuedAt: s.now,
	}
	lv.shards[queueIdx].waiting = append(lv.shards[queueIdx].waiting, r)
	s.reqs[id] = r
	s.stats.Admitted++
	s.emitLocked(Event{
		At: s.now, Kind: EventAdmitted, RequestID: id,
		Level: lv.cfg.Name, Schema: classification.FlowSchemaName,
		Distinguisher: classification.FlowDistinguisher, Queue: queueIdx, Seats: width,
		Detail: fmt.Sprintf("flow=%q hand=%v -> shard %d width=%d estimate=%s",
			classification.FlowDistinguisher, hand, queueIdx, width, duration),
	})
	return &Handle{s: s, id: id}, nil
}

// ---------------------------------------------------------------------------
// Dispatch, seat allocation, borrowing and preemption
// ---------------------------------------------------------------------------

func (s *Scheduler) dispatchLocked() int {
	started := 0
	for _, name := range s.levelOrder {
		started += s.dispatchLevelLocked(s.levels[name])
	}
	return started
}

func (s *Scheduler) dispatchLevelLocked(lv *levelState) int {
	started := 0
	blocked := make(map[int]bool)
	for {
		r := lv.pickCandidate(blocked)
		if r == nil {
			break
		}
		leases, ok := s.allocateSeatsLocked(lv, r.width)
		if !ok {
			// Higher-priority levels may reclaim borrowed leases from
			// lower-priority running requests and then retry allocation.
			for !ok && s.preemptOneLocked(lv) {
				leases, ok = s.allocateSeatsLocked(lv, r.width)
			}
		}
		if !ok {
			blocked[r.queueIdx] = true
			continue
		}
		s.startRequestLocked(lv, r, leases)
		started++
		s.stats.Dispatched++
		blocked = make(map[int]bool)
	}
	return started
}

// allocateSeatsLocked reserves width seats for a request of lv. Own nominal
// seats are used first; the remainder is borrowed from idle lendable seats
// of other levels subject to both the borrower's BorrowingCL and each
// lender's LendableCL. The ledger is rolled back on failure.
func (s *Scheduler) allocateSeatsLocked(lv *levelState, width int) ([]seatLease, bool) {
	leases := make([]seatLease, 0, width)

	ownFree := lv.cfg.NominalSeats - lv.ownUsed - lv.lent
	if ownFree < 0 {
		ownFree = 0
	}
	takeOwn := minInt(width, ownFree)
	if takeOwn > 0 {
		leases = append(leases, seatLease{lender: "", seats: takeOwn})
		lv.ownUsed += takeOwn
	}
	remaining := width - takeOwn

	borrowCL := roundPercent(lv.cfg.NominalSeats, lv.cfg.BorrowingLimitPercent)
	borrowBudget := borrowCL - lv.borrowed
	if borrowBudget < 0 {
		borrowBudget = 0
	}

	for remaining > 0 {
		allocatedThisPass := 0
		for _, lenderName := range s.levelOrder {
			if lenderName == lv.cfg.Name {
				continue
			}
			lender := s.levels[lenderName]
			lendCL := roundPercent(lender.cfg.NominalSeats, lender.cfg.LendablePercent)
			quotaFree := lendCL - lender.lent
			idle := lender.cfg.NominalSeats - lender.ownUsed - lender.lent
			if idle < 0 {
				idle = 0
			}
			supply := minInt(quotaFree, idle)
			supply = minInt(supply, borrowBudget)
			if supply <= 0 {
				continue
			}
			take := minInt(remaining, supply)
			leases = append(leases, seatLease{lender: lenderName, seats: take})
			lender.lent += take
			lv.borrowed += take
			borrowBudget -= take
			remaining -= take
			allocatedThisPass += take
			s.emitLocked(Event{
				At: s.now, Kind: EventBorrowed, Level: lv.cfg.Name, Seats: take,
				Detail: fmt.Sprintf("%s borrowed %d idle seat(s) from %s", lv.cfg.Name, take, lenderName),
			})
			if remaining == 0 {
				break
			}
		}
		if remaining == 0 || allocatedThisPass == 0 {
			break
		}
	}

	if remaining > 0 {
		for _, ls := range leases {
			if ls.lender == "" {
				lv.ownUsed -= ls.seats
			} else {
				lender := s.levels[ls.lender]
				lender.lent -= ls.seats
				lv.borrowed -= ls.seats
			}
		}
		return nil, false
	}

	lv.peakBorrowed = maxInt(lv.peakBorrowed, lv.borrowed)
	for _, other := range s.levels {
		other.peakLent = maxInt(other.peakLent, other.lent)
	}
	return leases, true
}

type victimCandidate struct {
	owner    *levelState
	req      *reqState
	priority int
}

// preemptOneLocked reclaims one borrowed lease bundle (the whole running
// request that holds it) from the lowest-priority eligible victim. The
// victim is released and requeued at the tail of its original shard.
func (s *Scheduler) preemptOneLocked(requester *levelState) bool {
	var victims []victimCandidate
	for _, name := range s.levelOrder {
		owner := s.levels[name]
		if owner.cfg.Priority >= requester.cfg.Priority {
			continue
		}
		for _, r := range owner.running {
			if hasBorrowedLease(r) {
				victims = append(victims, victimCandidate{
					owner:    owner,
					req:      r,
					priority: owner.cfg.Priority,
				})
			}
		}
	}
	if len(victims) == 0 {
		return false
	}
	sort.Slice(victims, func(i, j int) bool {
		a, b := victims[i], victims[j]
		if a.priority != b.priority {
			return a.priority < b.priority
		}
		if a.req.startedAt != b.req.startedAt {
			return a.req.startedAt < b.req.startedAt
		}
		return a.req.seq < b.req.seq
	})
	victim := victims[0]
	s.preemptRequestLocked(victim.owner, victim.req, requester)
	return true
}

func hasBorrowedLease(r *reqState) bool {
	for _, ls := range r.leases {
		if ls.lender != "" {
			return true
		}
	}
	return false
}

func (s *Scheduler) preemptRequestLocked(owner *levelState, r *reqState, requester *levelState) {
	reclaimedSeats := 0
	for _, ls := range r.leases {
		if ls.lender != "" {
			reclaimedSeats += ls.seats
		}
	}
	s.releaseLeasesLocked(owner, r)
	delete(owner.running, r.id)

	r.state = StatePreempted
	r.reason = ReasonPreempted
	r.errText = fmt.Sprintf("preempted by higher-priority level %s (priority %d > %d)",
		requester.cfg.Name, requester.cfg.Priority, owner.cfg.Priority)
	r.leases = nil
	r.startedAt = 0
	r.finishAt = 0

	// Requeue at the tail of the same shard with a fresh queue-age window.
	r.state = StateWaiting
	r.enqueuedAt = s.now
	owner.shards[r.queueIdx].waiting = append(owner.shards[r.queueIdx].waiting, r)

	s.stats.Preemptions++
	s.stats.Requeued++
	s.emitLocked(Event{
		At: s.now, Kind: EventReclaimed, RequestID: r.id,
		Level: requester.cfg.Name, Schema: r.cls.FlowSchemaName,
		Distinguisher: r.cls.FlowDistinguisher, Queue: r.queueIdx, Seats: reclaimedSeats,
		Detail: fmt.Sprintf("high-priority %s reclaimed %d borrowed seat(s) from %s",
			requester.cfg.Name, reclaimedSeats, owner.cfg.Name),
	})
	s.emitLocked(Event{
		At: s.now, Kind: EventPreempted, RequestID: r.id,
		Level: owner.cfg.Name, Schema: r.cls.FlowSchemaName,
		Distinguisher: r.cls.FlowDistinguisher, Queue: r.queueIdx, Seats: r.width,
		Detail: r.errText,
	})
	s.emitLocked(Event{
		At: s.now, Kind: EventRequeued, RequestID: r.id,
		Level: owner.cfg.Name, Queue: r.queueIdx,
		Detail: "preempted request requeued for retry",
	})
}

func (s *Scheduler) startRequestLocked(lv *levelState, r *reqState, leases []seatLease) {
	q := lv.shards[r.queueIdx]
	if len(q.waiting) > 0 && q.waiting[0] == r {
		q.waiting = q.waiting[1:]
	} else {
		lv.removeWaiter(r)
	}

	r.state = StateRunning
	r.startedAt = s.now
	r.finishAt = s.now + r.duration
	r.leases = leases
	r.attempts++
	r.reason = ""
	r.errText = ""
	q.nextR += r.work

	lv.running[r.id] = r
	lv.peakSeatsInUse = maxInt(lv.peakSeatsInUse, lv.seatsInUse())
	s.emitLocked(Event{
		At: s.now, Kind: EventDispatched, RequestID: r.id,
		Level: lv.cfg.Name, Schema: r.cls.FlowSchemaName,
		Distinguisher: r.cls.FlowDistinguisher, Queue: r.queueIdx, Seats: r.width,
		Detail: fmt.Sprintf("dispatched width=%d estimate=%s tagR=%d", r.width, r.duration, q.nextR),
	})
}

func (s *Scheduler) releaseLeasesLocked(owner *levelState, r *reqState) {
	for _, ls := range r.leases {
		if ls.lender == "" {
			owner.ownUsed -= ls.seats
			continue
		}
		lender := s.levels[ls.lender]
		if lender != nil {
			lender.lent -= ls.seats
		}
		owner.borrowed -= ls.seats
	}
}

func (s *Scheduler) completeDueLocked() {
	var due []*reqState
	for _, name := range s.levelOrder {
		for _, r := range s.levels[name].running {
			if r.state == StateRunning && r.finishAt <= s.now {
				due = append(due, r)
			}
		}
	}
	sort.Slice(due, func(i, j int) bool {
		if due[i].finishAt != due[j].finishAt {
			return due[i].finishAt < due[j].finishAt
		}
		return due[i].id < due[j].id
	})
	for _, r := range due {
		s.finishRequestLocked(r.owner, r, r.finishAt)
	}
}

func (s *Scheduler) finishRequestLocked(lv *levelState, r *reqState, finishedAt time.Duration) {
	s.releaseLeasesLocked(lv, r)
	delete(lv.running, r.id)
	r.state = StateCompleted
	r.finishedAt = finishedAt
	r.leases = nil
	s.stats.Completed++
	s.emitLocked(Event{
		At: s.now, Kind: EventCompleted, RequestID: r.id,
		Level: lv.cfg.Name, Schema: r.cls.FlowSchemaName,
		Distinguisher: r.cls.FlowDistinguisher, Queue: r.queueIdx, Seats: r.width,
		Detail: fmt.Sprintf("completed after %s", r.duration),
	})
}

func (s *Scheduler) evictTimeoutsLocked() {
	for _, name := range s.levelOrder {
		lv := s.levels[name]
		maxWait := lv.cfg.Queuing.MaxQueueWait
		for _, q := range lv.shards {
			kept := make([]*reqState, 0, len(q.waiting))
			for _, r := range q.waiting {
				if maxWait > 0 && s.now-r.enqueuedAt >= maxWait {
					r.state = StateEvicted
					r.reason = ReasonTimeout
					r.errText = fmt.Sprintf("queue wait %s exceeded MaxQueueWait %s",
						s.now-r.enqueuedAt, maxWait)
					s.stats.EvictedTimeout++
					s.emitLocked(Event{
						At: s.now, Kind: EventEvicted, RequestID: r.id,
						Level: lv.cfg.Name, Schema: r.cls.FlowSchemaName,
						Distinguisher: r.cls.FlowDistinguisher, Queue: q.index,
						Detail: r.errText,
					})
					continue
				}
				kept = append(kept, r)
			}
			q.waiting = kept
		}
	}
}

// ---------------------------------------------------------------------------
// Snapshots and events
// ---------------------------------------------------------------------------

func (s *Scheduler) emitLocked(ev Event) {
	s.events = append(s.events, ev)
	if s.eventSink != nil {
		s.eventSink(ev)
	}
}

func (s *Scheduler) infoLocked(id uint64) (HandleInfo, bool) {
	r := s.reqs[id]
	if r == nil {
		return HandleInfo{}, false
	}
	info := HandleInfo{
		ID:                r.id,
		ExternalID:        r.extID,
		State:             r.state,
		FlowSchema:        r.cls.FlowSchemaName,
		PriorityLevel:     r.cls.PriorityLevelName,
		FlowDistinguisher: r.cls.FlowDistinguisher,
		QueueIndex:        r.queueIdx,
		Seats:             r.width,
		EnqueuedAt:        r.enqueuedAt,
		StartedAt:         r.startedAt,
		FinishedAt:        r.finishedAt,
		RunDuration:       r.duration,
		Attempts:          r.attempts,
		Reason:            r.reason,
		Error:             r.errText,
	}
	if r.attempts > 0 && (r.state == StateRunning || r.state == StateCompleted) {
		info.WaitDuration = r.startedAt - r.enqueuedAt
	}
	return info, true
}

func (s *Scheduler) levelInfoLocked(lv *levelState) LevelInfo {
	info := LevelInfo{
		Name:                  lv.cfg.Name,
		Priority:              lv.cfg.Priority,
		NominalSeats:          lv.cfg.NominalSeats,
		BorrowingLimitPercent: lv.cfg.BorrowingLimitPercent,
		LendablePercent:       lv.cfg.LendablePercent,
		BorrowingCL:           roundPercent(lv.cfg.NominalSeats, lv.cfg.BorrowingLimitPercent),
		LendableCL:            roundPercent(lv.cfg.NominalSeats, lv.cfg.LendablePercent),
		Waiting:               lv.waitingCount(),
		Running:               lv.runningCount(),
		SeatsInUse:            lv.seatsInUse(),
		OwnSeatsUsed:          lv.ownUsed,
		BorrowedSeats:         lv.borrowed,
		LentSeats:             lv.lent,
		PeakSeatsInUse:        lv.peakSeatsInUse,
		PeakBorrowed:          lv.peakBorrowed,
		PeakLent:              lv.peakLent,
	}
	maxR := int64(0)
	for _, q := range lv.shards {
		info.Queues = append(info.Queues, QueueInfo{
			Index:            q.index,
			Waiting:          len(q.waiting),
			NextDispatchR:    q.nextR,
			QueueLengthLimit: lv.cfg.Queuing.QueueLengthLimit,
		})
		if q.nextR > maxR {
			maxR = q.nextR
		}
	}
	info.VirtualR = maxR
	return info
}
