package lora

import (
	"fmt"
	"sort"
)

// AdapterBatch is one adapter's requests inside a dispatched batch.
type AdapterBatch struct {
	Adapter  AdapterID
	Rank     int
	Requests []*Request
}

// BatchRecord is a dispatched step batch with its simulated execution window.
// Its requests pin the adapter reference counts until End.
type BatchRecord struct {
	ID       string
	At       Tick
	End      Tick
	Groups   []AdapterBatch
	Requests []*Request
}

// LoadDecision records a load admitted by one Plan.
type LoadDecision struct {
	Adapter  AdapterID
	Slot     int
	Start    Tick
	End      Tick
	Duration Tick
	FromHost bool
	Evicted  AdapterID
}

// BlockedLoad records a cold adapter whose admission was deferred.
type BlockedLoad struct {
	Adapter AdapterID
	Reason  string
	Detail  string
}

// Plan is the joint decision result of one scheduling step.
type Plan struct {
	At           Tick
	Batch        *BatchRecord
	StartedLoads []LoadDecision
	Blocked      []BlockedLoad
	TimedOut     []*Request
}

// StepReport bundles everything that happened at one tick.
type StepReport struct {
	At               Tick
	LoadsCompleted   []AdapterID
	BatchesCompleted []string
	Plan             *Plan
}

// AdapterStats are per-adapter counters and latency extrema.
type AdapterStats struct {
	Loads           int
	Evictions       int
	ServedRequests  int
	Timeouts        int
	TotalLoadTicks  int64
	MaxLoadTicks    int64
	MaxAdmitWait    Tick
	MaxCompleteWait Tick
}

// Stats is the node-wide deterministic accounting summary.
type Stats struct {
	Arrivals        int
	Completed       int
	TimedOut        int
	LateCompleted   int64
	BatchesLaunched int
	LoadsStarted    int
	LoadsCompleted  int
	Evictions       int
	LoadBlocked     int
	PeakVRAMUsed    int
	PeakHostUsed    int
	MaxBatchKinds   int
	MaxQueueDepth   int
	TotalLoadTicks  int64
	MaxLoadTicks    int64
	MaxAdmitWait    Tick
	MaxCompleteWait Tick
	ByAdapter       map[AdapterID]*AdapterStats
}

// Scheduler is the deterministic Multi-LoRA scheduling engine. It owns the
// slot pool, the request queue, active batches and the event trace.
type Scheduler struct {
	cfg    Config
	pool   *Pool
	events []Event

	requests map[string]*Request
	queue    []*Request
	active   map[string]*BatchRecord

	batchSeq      int
	maxBatchKinds int
	maxQueueDepth int
	lastPlan      *Plan
}

// New builds a scheduler and validates the configuration.
func New(cfg Config) (*Scheduler, error) {
	cfg = cfg.withDefaults()
	if err := cfg.validate(); err != nil {
		return nil, err
	}
	s := &Scheduler{
		cfg:      cfg,
		requests: make(map[string]*Request),
		active:   make(map[string]*BatchRecord),
	}
	s.pool = newPool(cfg, s.recordEvent)
	return s, nil
}

func (s *Scheduler) recordEvent(ev Event) {
	s.events = append(s.events, ev)
}

// Config returns the effective configuration.
func (s *Scheduler) Config() Config { return s.cfg }

// Pool exposes the slot manager (mainly for inspection and tests).
func (s *Scheduler) Pool() *Pool { return s.pool }

// RegisterAdapter registers a LoRA adapter spec with the node.
func (s *Scheduler) RegisterAdapter(spec AdapterSpec) error {
	return s.pool.Register(spec)
}

// Submit validates and enqueues a request. It returns an error when the
// request is malformed, references an unknown adapter, has a rank mismatch or
// duplicates an existing request ID.
func (s *Scheduler) Submit(req *Request) error {
	if req == nil {
		return fmt.Errorf("lora: cannot submit nil request")
	}
	if req.ID == "" {
		return fmt.Errorf("lora: request ID must not be empty")
	}
	if _, exists := s.requests[req.ID]; exists {
		return fmt.Errorf("lora: duplicate request ID %q", req.ID)
	}
	rt, ok := s.pool.runtime(req.Adapter)
	if !ok {
		return fmt.Errorf("lora: request %q references unknown adapter %q", req.ID, req.Adapter)
	}
	if req.Rank != rt.spec.Rank {
		return fmt.Errorf("lora: request %q rank %d does not match adapter %q rank %d",
			req.ID, req.Rank, req.Adapter, rt.spec.Rank)
	}
	if req.SLO == 0 {
		req.SLO = SLOStandard
	}
	req.State = RequestQueued
	s.requests[req.ID] = req
	s.queue = append(s.queue, req)
	s.recordEvent(Event{
		Tick: req.Arrival, Type: EvRequestArrived, Adapter: req.Adapter,
		RequestID: req.ID, Detail: fmt.Sprintf("rank=%d slo=%d deadline=%d", req.Rank, req.SLO, req.Deadline),
	})
	return nil
}

// Events returns a copy of the ordered trace events.
func (s *Scheduler) Events() []Event {
	out := make([]Event, len(s.events))
	copy(out, s.events)
	return out
}

// RequestList returns all requests sorted by ID for deterministic inspection.
func (s *Scheduler) RequestList() []*Request {
	out := make([]*Request, 0, len(s.requests))
	for _, req := range s.requests {
		out = append(out, req)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ID < out[j].ID })
	return out
}

// Snapshot returns a point-in-time node snapshot.
func (s *Scheduler) Snapshot(now Tick) Snapshot {
	snap := s.pool.Snapshot(now)
	snap.Queued = len(s.queue)
	running := 0
	for _, req := range s.requests {
		if req.State == RequestRunning {
			running++
		}
	}
	snap.Running = running
	return snap
}

// LastPlan returns the most recent Plan produced by OnTick/Plan.
func (s *Scheduler) LastPlan() *Plan { return s.lastPlan }

// OnTick advances all due load and batch completions, expires deadlines and
// runs one joint batching/scheduling decision at tick now.
func (s *Scheduler) OnTick(now Tick) *StepReport {
	rep := &StepReport{At: now}
	rep.LoadsCompleted = s.pool.CompleteLoadsDue(now)
	rep.BatchesCompleted = s.completeBatchesDue(now)
	rep.Plan = s.Plan(now)
	if len(s.queue) > s.maxQueueDepth {
		s.maxQueueDepth = len(s.queue)
	}
	return rep
}

func (s *Scheduler) completeBatchesDue(now Tick) []string {
	var due []*BatchRecord
	for _, b := range s.active {
		if now >= b.End {
			due = append(due, b)
		}
	}
	sort.Slice(due, func(i, j int) bool {
		if due[i].End != due[j].End {
			return due[i].End < due[j].End
		}
		return due[i].ID < due[j].ID
	})
	var ids []string
	for _, b := range due {
		for _, ag := range b.Groups {
			s.pool.Unpin(ag.Adapter, len(ag.Requests))
		}
		for _, req := range b.Requests {
			req.State = RequestCompleted
			req.CompleteTick = now
			if req.Deadline > 0 && now > req.Deadline {
				req.Late = true
			}
		}
		delete(s.active, b.ID)
		ids = append(ids, b.ID)
		s.recordEvent(Event{
			Tick: now, Type: EvBatchCompleted, BatchID: b.ID,
			Detail: fmt.Sprintf("adapters=%d requests=%d ended=%d", len(b.Groups), len(b.Requests), b.End),
		})
	}
	return ids
}

// Plan performs the joint per-step decision without advancing the clock. It
// expires deadlined requests, aggregates queued demand by adapter, selects
// at most MaxLoRAsPerBatch Ready adapters for the batch (pinning their
// references), and admits cold loads in priority order while respecting the
// refcount-zero LRU eviction rule.
func (s *Scheduler) Plan(now Tick) *Plan {
	plan := &Plan{At: now}

	// 1. Expire requests whose deadline has passed while still queued.
	queued := make([]*Request, 0, len(s.queue))
	for _, req := range s.queue {
		if req.Deadline > 0 && now >= req.Deadline {
			req.State = RequestTimedOut
			plan.TimedOut = append(plan.TimedOut, req)
			s.recordEvent(Event{
				Tick: now, Type: EvRequestTimeout, Adapter: req.Adapter,
				RequestID: req.ID, Reason: ReasonDeadlineExceeded,
				Detail: fmt.Sprintf("arrival=%d deadline=%d", req.Arrival, req.Deadline),
			})
			continue
		}
		queued = append(queued, req)
	}

	// 2. Aggregate demand and rank groups with the joint policy.
	groups := buildDemandGroups(queued)
	ranked := rankGroups(groups, s.pool.State, now, s.cfg)

	// 3. Select the batch from Ready groups in rank order, capped by the
	//    per-step distinct LoRA kind limit. Batch pinning happens before any
	//    load admission so the same decision never evicts an adapter the
	//    batch is using.
	batchAdapters := make(map[AdapterID]bool)
	var selected []*demandGroup
	for _, g := range ranked {
		if s.pool.State(g.adapter) != AdapterReady {
			continue
		}
		if len(selected) >= s.cfg.MaxLoRAsPerBatch {
			break
		}
		selected = append(selected, g)
		batchAdapters[g.adapter] = true
	}

	if len(selected) > 0 {
		s.batchSeq++
		batchID := fmt.Sprintf("batch-%d", s.batchSeq)
		record := &BatchRecord{ID: batchID, At: now, End: now + s.cfg.StepTicks}
		summary := ""
		for _, g := range selected {
			ag := AdapterBatch{Adapter: g.adapter, Rank: g.reqs[0].Rank, Requests: g.reqs}
			record.Groups = append(record.Groups, ag)
			record.Requests = append(record.Requests, g.reqs...)
			s.pool.Pin(g.adapter, len(g.reqs), now)
			for _, req := range g.reqs {
				req.State = RequestRunning
				req.AdmitTick = now
				req.BatchID = batchID
			}
			if summary != "" {
				summary += " "
			}
			summary += fmt.Sprintf("%s:%d", g.adapter, len(g.reqs))
		}
		s.active[batchID] = record
		plan.Batch = record
		if len(record.Groups) > s.maxBatchKinds {
			s.maxBatchKinds = len(record.Groups)
		}
		s.recordEvent(Event{
			Tick: now, Type: EvBatchPlanned, BatchID: batchID,
			Detail: fmt.Sprintf("kinds=%d end=%d [%s]", len(record.Groups), record.End, summary),
		})
	}

	// Adapters still carrying queued demand are soft-protected from LRU
	// eviction in this step: the hard safety floor is refcount==0, and an
	// idle Ready slot with pending demand should not be recycled when it is
	// about to be served.
	protected := make(map[AdapterID]bool)
	for _, g := range ranked {
		if !batchAdapters[g.adapter] {
			protected[g.adapter] = true
		}
	}

	// 4. Admit cold (Unloaded) adapters in priority order. Loading adapters
	//    are already in flight; Ready adapters are either batched above or
	//    waiting for a later step under the kind cap.
	for _, g := range ranked {
		if s.pool.State(g.adapter) != AdapterUnloaded {
			continue
		}
		res, err := s.pool.StartLoad(g.adapter, now, protected)
		if err != nil {
			reason := ReasonNoEvictableSlot
			if err == ErrAllVRAMPinned {
				reason = ReasonAllVRAMSlicesPinned
			} else if err == ErrHostPinned {
				reason = ReasonHostCachePinned
			}
			plan.Blocked = append(plan.Blocked, BlockedLoad{
				Adapter: g.adapter, Reason: reason, Detail: err.Error(),
			})
			s.recordEvent(Event{
				Tick: now, Type: EvLoadBlocked, Adapter: g.adapter,
				Reason: reason, Detail: err.Error(),
			})
			continue
		}
		plan.StartedLoads = append(plan.StartedLoads, LoadDecision{
			Adapter: res.Adapter, Slot: res.Slot, Start: res.Start, End: res.End,
			Duration: res.Duration, FromHost: res.FromHost, Evicted: res.Evicted,
		})
	}

	// 5. Rebuild the queue from request states.
	s.queue = s.queue[:0]
	for _, req := range s.requests {
		if req.State == RequestQueued {
			s.queue = append(s.queue, req)
		}
	}
	// Deterministic queue order despite the map-backed request table.
	sort.Slice(s.queue, func(i, j int) bool {
		if s.queue[i].Arrival != s.queue[j].Arrival {
			return s.queue[i].Arrival < s.queue[j].Arrival
		}
		return s.queue[i].ID < s.queue[j].ID
	})

	s.lastPlan = plan
	return plan
}

// Stats computes the accounting summary from requests and the event trace.
func (s *Scheduler) Stats() Stats {
	st := Stats{ByAdapter: make(map[AdapterID]*AdapterStats)}
	ensure := func(id AdapterID) *AdapterStats {
		as := st.ByAdapter[id]
		if as == nil {
			as = &AdapterStats{}
			st.ByAdapter[id] = as
		}
		return as
	}
	for _, req := range s.requests {
		st.Arrivals++
		as := ensure(req.Adapter)
		switch req.State {
		case RequestCompleted:
			st.Completed++
			as.ServedRequests++
			wait := req.CompleteTick - req.Arrival
			if wait > st.MaxCompleteWait {
				st.MaxCompleteWait = wait
			}
			if wait > as.MaxCompleteWait {
				as.MaxCompleteWait = wait
			}
			admitWait := req.AdmitTick - req.Arrival
			if admitWait > st.MaxAdmitWait {
				st.MaxAdmitWait = admitWait
			}
			if admitWait > as.MaxAdmitWait {
				as.MaxAdmitWait = admitWait
			}
			if req.Late {
				st.LateCompleted++
			}
		case RequestTimedOut:
			st.TimedOut++
			as.Timeouts++
		}
	}
	for _, ev := range s.events {
		switch ev.Type {
		case EvBatchPlanned:
			st.BatchesLaunched++
		case EvLoadStarted:
			st.LoadsStarted++
			ensure(ev.Adapter).Loads++
		case EvLoadCompleted:
			st.LoadsCompleted++
			as := ensure(ev.Adapter)
			as.TotalLoadTicks += ev.Ticks
			if ev.Ticks > as.MaxLoadTicks {
				as.MaxLoadTicks = ev.Ticks
			}
			st.TotalLoadTicks += ev.Ticks
			if ev.Ticks > st.MaxLoadTicks {
				st.MaxLoadTicks = ev.Ticks
			}
		case EvEvictStarted:
			st.Evictions++
			ensure(ev.Adapter).Evictions++
		case EvLoadBlocked:
			st.LoadBlocked++
		}
	}
	st.PeakVRAMUsed = s.pool.PeakVRAMUsed()
	st.PeakHostUsed = s.pool.PeakHostUsed()
	st.MaxBatchKinds = s.maxBatchKinds
	st.MaxQueueDepth = s.maxQueueDepth
	return st
}

// ValidateInvariants checks reference-count safety, slot hard caps and
// state-machine consistency. It is intended for deterministic simulation
// assertion and can be called after every tick.
func (s *Scheduler) ValidateInvariants() error {
	expectedRefs := make(map[AdapterID]int)
	for _, b := range s.active {
		if len(b.Groups) > s.cfg.MaxLoRAsPerBatch {
			return fmt.Errorf("lora invariant: batch %s has %d adapter kinds > cap %d",
				b.ID, len(b.Groups), s.cfg.MaxLoRAsPerBatch)
		}
		for _, ag := range b.Groups {
			if s.pool.State(ag.Adapter) != AdapterReady {
				return fmt.Errorf("lora invariant: batch %s references non-Ready adapter %s", b.ID, ag.Adapter)
			}
			expectedRefs[ag.Adapter] += len(ag.Requests)
		}
	}
	for _, req := range s.queue {
		if req.State != RequestQueued {
			return fmt.Errorf("lora invariant: queued request %s has state %s", req.ID, req.State)
		}
	}
	for _, req := range s.requests {
		if req.State == RequestRunning {
			if _, ok := s.active[req.BatchID]; !ok {
				return fmt.Errorf("lora invariant: running request %s missing active batch %s", req.ID, req.BatchID)
			}
		}
	}
	return s.pool.checkConsistency(expectedRefs)
}
