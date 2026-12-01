package pool

import (
	"fmt"
	"sort"
	"time"
)

// instance is the internal mutable representation of a managed instance.
type instance struct {
	id        string
	seq       int
	state     InstanceState
	target    InstanceState // state a Starting instance transitions to on ready
	load      int
	capacity  int
	createdAt time.Time
	readyAt   time.Time
	drainAt   time.Time
}

// request is the internal mutable representation of a tracked request.
type request struct {
	id          string
	inst        *instance
	state       RequestState
	placement   Placement
	createdAt   time.Time
	startedAt   time.Time
	readyAt     time.Time
	completedAt time.Time
}

// concurrencySample is a point-in-time total-load observation used by the
// sliding-window peak calculation.
type concurrencySample struct {
	at    time.Time
	value int
}

// pool owns the state of one function. All methods are called with the
// Manager mutex held.
type pool struct {
	cfg   Config
	clock Clock

	instSeq int

	instances map[string]*instance
	requests  map[string]*request
	queue     []string

	samples []concurrencySample

	lastTrafficScaleUpAt time.Time
	lastScaleDownAt      time.Time

	stats  Stats
	events []Event
}

func newPool(cfg Config, clock Clock, now time.Time) *pool {
	p := &pool{
		cfg:       cfg,
		clock:     clock,
		instances: make(map[string]*instance),
		requests:  make(map[string]*request),
	}
	// The cooldown epoch starts at registration so the baseline fleet does not
	// trigger an immediate scale-down wave.
	p.lastTrafficScaleUpAt = now

	// Resident minimum instances are already running at registration.
	for i := 0; i < cfg.MinInstances; i++ {
		if len(p.instances) >= cfg.MaxInstances {
			break
		}
		in := p.newInstance(StateActive, StateActive, now)
		in.readyAt = now
	}
	// The initial warm pool is pre-warmed by the platform.
	for i := 0; i < cfg.WarmPoolSize; i++ {
		if len(p.instances) >= cfg.MaxInstances {
			break
		}
		in := p.newInstance(StateWarm, StateWarm, now)
		in.readyAt = now
	}
	return p
}

func (p *pool) newInstance(state, target InstanceState, now time.Time) *instance {
	p.instSeq++
	in := &instance{
		id:        fmt.Sprintf("%s-inst-%04d", p.cfg.FunctionID, p.instSeq),
		seq:       p.instSeq,
		state:     state,
		target:    target,
		capacity:  p.cfg.MaxConcurrency,
		createdAt: now,
	}
	if state == StateStarting {
		in.readyAt = now.Add(p.cfg.ColdStartDuration)
	} else {
		in.readyAt = now
	}
	p.instances[in.id] = in
	p.stats.InstancesCreated++
	return in
}

func (p *pool) emit(typ EventType, in *instance) {
	ev := Event{Type: typ, FunctionID: p.cfg.FunctionID, At: p.clock.Now()}
	if in != nil {
		ev.InstanceID = in.id
	}
	p.events = append(p.events, ev)
}

func (p *pool) drainEvents() []Event {
	if len(p.events) == 0 {
		return nil
	}
	events := p.events
	p.events = nil
	return events
}

// sortedInstances returns instances ordered by allocation sequence, which
// makes all tie-breaks and event ordering deterministic.
func (p *pool) sortedInstances() []*instance {
	out := make([]*instance, 0, len(p.instances))
	for _, in := range p.instances {
		out = append(out, in)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].seq < out[j].seq })
	return out
}

func (p *pool) totalLoad() int {
	total := 0
	for _, in := range p.instances {
		total += in.load
	}
	return total
}

func (p *pool) recordSample(now time.Time) {
	p.samples = append(p.samples, concurrencySample{at: now, value: p.totalLoad()})
}

// submit enqueues the request and runs the placement dispatch loop.
func (p *pool) submit(id string) (Assignment, error) {
	now := p.clock.Now()
	if _, exists := p.requests[id]; exists {
		return Assignment{}, ErrDuplicateRequest
	}
	req := &request{
		id:        id,
		state:     RequestQueued,
		placement: PlacementQueued,
		createdAt: now,
	}
	p.requests[id] = req
	p.queue = append(p.queue, id)
	p.stats.RequestsSubmitted++
	if len(p.queue) > p.stats.QueueMaxLength {
		p.stats.QueueMaxLength = len(p.queue)
	}
	p.dispatch()
	return p.assignment(req), nil
}

// complete reports a request finished by the runtime.
func (p *pool) complete(id string) error {
	req, ok := p.requests[id]
	if !ok {
		return ErrRequestNotFound
	}
	if req.state == RequestCompleted {
		return nil
	}
	if req.state != RequestRunning {
		return ErrRequestNotRunning
	}
	now := p.clock.Now()
	req.state = RequestCompleted
	req.completedAt = now
	if req.inst != nil {
		req.inst.load--
		if req.inst.load < 0 {
			req.inst.load = 0
		}
	}
	p.stats.RequestsCompleted++
	p.recordSample(now)
	// Freed slots may admit overflow requests.
	p.dispatch()
	return nil
}

// tick advances all time-driven decisions for the pool.
func (p *pool) tick() []Event {
	now := p.clock.Now()
	p.processStarting(now)
	p.processDraining(now)
	p.reconcileWarm(now)
	p.evaluateScaleDown(now)
	p.dispatch()
	return p.drainEvents()
}

// nextDeadline reports the earliest readiness time of a starting instance.
func (p *pool) nextDeadline() time.Time {
	var deadline time.Time
	for _, in := range p.instances {
		if in.state != StateStarting {
			continue
		}
		if deadline.IsZero() || in.readyAt.Before(deadline) {
			deadline = in.readyAt
		}
	}
	return deadline
}

// dispatch places queued requests in FIFO order until the head cannot be
// placed. Because every request has identical capacity requirements, a failed
// head means no later request can be placed either.
func (p *pool) dispatch() {
	for len(p.queue) > 0 {
		id := p.queue[0]
		req := p.requests[id]
		if req == nil || req.state != RequestQueued {
			p.queue = p.queue[1:]
			continue
		}
		if !p.route(req) {
			return
		}
		p.queue = p.queue[1:]
	}
}

// route implements the placement priority:
//  1. least-loaded non-full Active instance;
//  2. borrow a ready Warm instance (promote to Active);
//  3. reuse a Draining instance with free slots after a traffic spike;
//  4. coalesce onto an in-flight request-driven cold start with room;
//  5. trigger a new cold start while below MaxInstances;
//  6. otherwise remain queued under the hard quota.
func (p *pool) route(req *request) bool {
	now := p.clock.Now()

	if in := p.pickLeastLoadedActive(); in != nil {
		p.bind(req, in, PlacementActive, RequestRunning, now)
		return true
	}

	if in := p.pickOldestWarm(); in != nil {
		in.state = StateActive
		p.stats.WarmBorrows++
		p.bind(req, in, PlacementWarmBorrow, RequestRunning, now)
		return true
	}

	if in := p.pickDrainingWithRoom(); in != nil {
		in.state = StateActive
		in.drainAt = time.Time{}
		p.stats.DrainingReused++
		p.emit(EventDrainingReactivated, in)
		p.bind(req, in, PlacementDrainingReuse, RequestRunning, now)
		return true
	}

	if in := p.pickStartingWithRoom(); in != nil {
		p.stats.CoalescedRequests++
		p.bind(req, in, PlacementCoalesced, RequestStarting, now)
		return true
	}

	if len(p.instances) < p.cfg.MaxInstances {
		in := p.newInstance(StateStarting, StateActive, now)
		p.lastTrafficScaleUpAt = now
		p.stats.ColdStarts++
		p.bind(req, in, PlacementColdStart, RequestStarting, now)
		return true
	}

	req.state = RequestQueued
	req.placement = PlacementQueued
	return false
}

func (p *pool) pickLeastLoadedActive() *instance {
	var best *instance
	for _, in := range p.instances {
		if in.state != StateActive || in.load >= in.capacity {
			continue
		}
		if best == nil || in.load < best.load || (in.load == best.load && in.seq < best.seq) {
			best = in
		}
	}
	return best
}

func (p *pool) pickOldestWarm() *instance {
	var best *instance
	for _, in := range p.instances {
		if in.state != StateWarm {
			continue
		}
		if best == nil || in.seq < best.seq {
			best = in
		}
	}
	return best
}

func (p *pool) pickDrainingWithRoom() *instance {
	var best *instance
	for _, in := range p.instances {
		if in.state != StateDraining || in.load >= in.capacity {
			continue
		}
		if best == nil || in.load < best.load || (in.load == best.load && in.seq < best.seq) {
			best = in
		}
	}
	return best
}

// pickStartingWithRoom only considers request-driven cold starts
// (target Active). Warm-pool replenishment starts are not shared with traffic.
func (p *pool) pickStartingWithRoom() *instance {
	var best *instance
	for _, in := range p.instances {
		if in.state != StateStarting || in.target != StateActive || in.load >= in.capacity {
			continue
		}
		if best == nil || in.seq < best.seq {
			best = in
		}
	}
	return best
}

func (p *pool) bind(req *request, in *instance, placement Placement, state RequestState, now time.Time) {
	req.inst = in
	req.placement = placement
	req.state = state
	in.load++
	if state == RequestRunning {
		req.startedAt = now
		req.readyAt = now
	} else {
		req.readyAt = in.readyAt
	}
	p.recordSample(now)
}

// processStarting promotes cold-start instances whose readiness deadline has
// been reached and flips their coalesced requests to running.
func (p *pool) processStarting(now time.Time) {
	for _, in := range p.sortedInstances() {
		if in.state != StateStarting || now.Before(in.readyAt) {
			continue
		}
		in.state = in.target
		if in.target == StateActive {
			for _, req := range p.requests {
				if req.inst == in && req.state == RequestStarting {
					req.state = RequestRunning
					req.startedAt = in.readyAt
				}
			}
			p.emit(EventInstanceReady, in)
		} else {
			p.emit(EventWarmReady, in)
		}
	}
}

// processDraining reclaims Draining instances whose in-flight load is zero.
func (p *pool) processDraining(now time.Time) {
	for _, in := range p.sortedInstances() {
		if in.state != StateDraining || in.load > 0 {
			continue
		}
		delete(p.instances, in.id)
		p.stats.InstancesReclaimed++
		p.emit(EventInstanceReclaimed, in)
	}
}

// reconcileWarm replenishes the warm pool toward WarmPoolSize. In-flight
// warm-up starts count toward the target so replenishment does not overshoot.
// Creation is bounded by MaxInstances.
func (p *pool) reconcileWarm(now time.Time) {
	target := p.cfg.WarmPoolSize
	if target <= 0 {
		return
	}
	warmManaged := 0
	live := len(p.instances)
	for _, in := range p.instances {
		switch {
		case in.state == StateWarm:
			warmManaged++
		case in.state == StateStarting && in.target == StateWarm:
			warmManaged++
		}
	}
	for warmManaged < target && live < p.cfg.MaxInstances {
		created := p.newInstance(StateStarting, StateWarm, now)
		p.stats.WarmCreated++
		p.emit(EventWarmCreated, created)
		warmManaged++
		live++
	}
}

// evaluateScaleDown applies the debounced scale-down policy: sliding-window
// peak concurrency determines the desired Active count, and the cooldown
// gates waves. Excess least-loaded Active instances are marked Draining.
func (p *pool) evaluateScaleDown(now time.Time) {
	if p.cfg.ScaleDownCooldown > 0 {
		if now.Sub(p.lastTrafficScaleUpAt) < p.cfg.ScaleDownCooldown {
			return
		}
		if !p.lastScaleDownAt.IsZero() && now.Sub(p.lastScaleDownAt) < p.cfg.ScaleDownCooldown {
			return
		}
	}

	peak := p.peakConcurrency(now)
	p.stats.PeakConcurrency = peak

	desired := p.cfg.MinInstances
	if needed := (peak + p.cfg.MaxConcurrency - 1) / p.cfg.MaxConcurrency; needed > desired {
		desired = needed
	}

	active := make([]*instance, 0)
	for _, in := range p.instances {
		if in.state == StateActive {
			active = append(active, in)
		}
	}
	sort.Slice(active, func(i, j int) bool {
		if active[i].load != active[j].load {
			return active[i].load < active[j].load
		}
		return active[i].seq < active[j].seq
	})

	excess := len(active) - desired
	if excess <= 0 {
		return
	}
	for i := 0; i < excess; i++ {
		in := active[i]
		in.state = StateDraining
		in.drainAt = now
		p.stats.DrainMarked++
		p.emit(EventDrainMarked, in)
	}
	p.lastScaleDownAt = now
	p.stats.ScaleDownWaves++
}

// peakConcurrency returns the maximum total-load sample inside the sliding
// window ending at now and prunes expired samples.
func (p *pool) peakConcurrency(now time.Time) int {
	cutoff := now.Add(-p.cfg.PeakWindow)
	kept := p.samples[:0]
	peak := 0
	for _, s := range p.samples {
		if s.at.Before(cutoff) {
			continue
		}
		kept = append(kept, s)
		if s.value > peak {
			peak = s.value
		}
	}
	p.samples = kept
	return peak
}

func (p *pool) assignment(req *request) Assignment {
	a := Assignment{
		RequestID:  req.id,
		FunctionID: p.cfg.FunctionID,
		Placement:  req.placement,
		State:      req.state,
		CreatedAt:  req.createdAt,
		StartedAt:  req.startedAt,
		ReadyAt:    req.readyAt,
	}
	if req.inst != nil {
		a.InstanceID = req.inst.id
	}
	if req.state == RequestQueued {
		for i, id := range p.queue {
			if id == req.id {
				a.QueuePos = i + 1
				break
			}
		}
	}
	return a
}

func (p *pool) snapshot(now time.Time) Snapshot {
	instances := p.sortedInstances()
	infos := make([]InstanceInfo, 0, len(instances))
	for _, in := range instances {
		infos = append(infos, InstanceInfo{
			ID:         in.id,
			FunctionID: p.cfg.FunctionID,
			State:      in.state,
			Load:       in.load,
			Capacity:   in.capacity,
			CreatedAt:  in.createdAt,
			ReadyAt:    in.readyAt,
			DrainAt:    in.drainAt,
		})
	}

	reqs := make([]*request, 0, len(p.requests))
	for _, req := range p.requests {
		reqs = append(reqs, req)
	}
	sort.Slice(reqs, func(i, j int) bool {
		if reqs[i].createdAt != reqs[j].createdAt {
			return reqs[i].createdAt.Before(reqs[j].createdAt)
		}
		return reqs[i].id < reqs[j].id
	})
	requestInfos := make([]RequestInfo, 0, len(reqs))
	for _, req := range reqs {
		info := RequestInfo{
			ID:          req.id,
			FunctionID:  p.cfg.FunctionID,
			State:       req.state,
			Placement:   req.placement,
			CreatedAt:   req.createdAt,
			StartedAt:   req.startedAt,
			ReadyAt:     req.readyAt,
			CompletedAt: req.completedAt,
		}
		if req.inst != nil {
			info.InstanceID = req.inst.id
		}
		requestInfos = append(requestInfos, info)
	}

	peak := p.peakConcurrency(now)
	stats := p.stats
	stats.PeakConcurrency = peak

	return Snapshot{
		Config:      p.cfg,
		Now:         now,
		Instances:   infos,
		Requests:    requestInfos,
		QueueLength: len(p.queue),
		PeakWindow:  peak,
		Stats:       stats,
	}
}
