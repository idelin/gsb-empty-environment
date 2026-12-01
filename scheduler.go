package scheduler

import (
	"fmt"
	"sort"
)

type sequence struct {
	request       Request
	seqNo         uint64
	state         State
	generated     int
	kvTokens      int
	blocks        int
	waitSince     int64
	admittedStep  int64
	lastScheduled int64
	preemptedAt   int64
	preemptions   int
}

func (q *sequence) contextTokens() int {
	return q.request.PromptTokens + q.generated
}

func (q *sequence) active() bool {
	return q.state == StatePrefill || q.state == StateDecode
}

// Scheduler coordinates priority queues, token work, and KV-cache residency.
// It is not safe for concurrent use.
type Scheduler struct {
	cfg           Config
	iter          int64
	nextSeq       uint64
	seqs          []*sequence
	byID          map[string]*sequence
	blocks        int
	prefillLeader *sequence
	stats         Stats
}

// New creates a scheduler and validates its hard limits.
func New(cfg Config) (*Scheduler, error) {
	normalized, err := normalizeConfig(cfg)
	if err != nil {
		return nil, err
	}
	return &Scheduler{
		cfg:  normalized,
		byID: make(map[string]*sequence),
	}, nil
}

// NewScheduler is an alias for New.
func NewScheduler(cfg Config) (*Scheduler, error) {
	return New(cfg)
}

// Config returns the normalized scheduler configuration.
func (s *Scheduler) Config() Config {
	return s.cfg
}

// Iteration returns the index that the next Step call will use.
func (s *Scheduler) Iteration() int64 {
	return s.iter
}

// Submit adds a request. If its ArrivalStep is in the past, it becomes ready at
// the next iteration.
func (s *Scheduler) Submit(req Request) error {
	if req.ID == "" {
		return fmt.Errorf("scheduler: request ID cannot be empty")
	}
	if _, exists := s.byID[req.ID]; exists {
		return fmt.Errorf("scheduler: duplicate request ID %q", req.ID)
	}
	if req.PromptTokens <= 0 {
		return fmt.Errorf("scheduler: request %q PromptTokens must be positive", req.ID)
	}
	if req.MaxNewTokens <= 0 {
		return fmt.Errorf("scheduler: request %q MaxNewTokens must be positive", req.ID)
	}
	if req.ArrivalStep < 0 {
		return fmt.Errorf("scheduler: request %q ArrivalStep cannot be negative", req.ID)
	}

	maxInt := int(^uint(0) >> 1)
	if req.PromptTokens > maxInt-req.MaxNewTokens {
		return fmt.Errorf("scheduler: request %q context length overflows int", req.ID)
	}
	maxContext := req.PromptTokens + req.MaxNewTokens
	if blocksForTokens(maxContext, s.cfg.BlockSizeTokens) > s.cfg.KVBlockCapacity {
		return fmt.Errorf(
			"scheduler: request %q needs %d KV blocks at maximum context, capacity is %d",
			req.ID,
			blocksForTokens(maxContext, s.cfg.BlockSizeTokens),
			s.cfg.KVBlockCapacity,
		)
	}

	readyAt := req.ArrivalStep
	if readyAt < s.iter {
		readyAt = s.iter
	}
	req.ArrivalStep = readyAt

	q := &sequence{
		request:       req,
		seqNo:         s.nextSeq,
		state:         StateWaiting,
		waitSince:     readyAt,
		admittedStep:  -1,
		lastScheduled: -1,
		preemptedAt:   -1,
	}
	s.nextSeq++
	s.seqs = append(s.seqs, q)
	s.byID[req.ID] = q
	s.stats.Submitted++
	return nil
}

// AddRequest is an alias for Submit.
func (s *Scheduler) AddRequest(req Request) error {
	return s.Submit(req)
}

// Step schedules one iteration under the configured token, sequence, and KV
// block limits. The returned plan is deterministic for identical scheduler
// state and submissions.
func (s *Scheduler) Step() (StepPlan, error) {
	plan := StepPlan{
		Iteration:       s.iter,
		KVBlockCapacity: s.cfg.KVBlockCapacity,
	}
	activeCount := s.activeCount()
	scheduled := make(map[string]bool)

	decodes := s.decodes()
	sort.SliceStable(decodes, func(i, j int) bool {
		return decodeOrder(decodes[i], decodes[j])
	})

	for _, q := range decodes {
		if plan.UsedTokens >= s.cfg.MaxNumBatchedTokens {
			break
		}
		if q.state != StateDecode {
			continue
		}

		need := blocksForTokens(q.kvTokens+1, s.cfg.BlockSizeTokens) - q.blocks
		if need > 0 && s.freeBlocks() < need {
			if victim := s.chooseVictim(q, scheduled); victim != nil {
				if s.preempt(victim, q.request.ID, "decode KV growth", &plan) {
					activeCount--
				}
			}
		}
		need = blocksForTokens(q.kvTokens+1, s.cfg.BlockSizeTokens) - q.blocks
		if need > s.freeBlocks() {
			continue
		}
		if err := s.reserve(q, need, "decode KV growth", &plan); err != nil {
			return StepPlan{}, err
		}

		start := q.kvTokens
		q.generated++
		q.kvTokens++
		q.lastScheduled = s.iter
		scheduled[q.request.ID] = true

		plan.Items = append(plan.Items, BatchItem{
			RequestID:            q.request.ID,
			Phase:                PhaseDecode,
			Priority:             q.request.Priority,
			StartToken:           start,
			NumTokens:            1,
			ContextTokens:        q.contextTokens(),
			PrefillOffsetAfter:   q.kvTokens,
			KVBlocksAdded:        need,
			KVBlocksAfter:        q.blocks,
			GeneratedTokensAfter: q.generated,
		})
		plan.UsedTokens++
		s.stats.DecodeTokens++

		if q.generated >= q.request.MaxNewTokens {
			s.finish(q, &plan)
			activeCount--
		}
	}

	prefills := s.prefillCandidates()
	sort.SliceStable(prefills, func(i, j int) bool {
		return s.prefillOrder(prefills[i], prefills[j])
	})
	if s.prefillLeader != nil && s.prefillLeader.state != StatePrefill {
		s.prefillLeader = nil
	}

	for _, q := range prefills {
		if q.preemptedAt == s.iter {
			continue
		}
		if q.state != StatePrefill && q.state != StateWaiting {
			continue
		}
		if len(plan.Items) >= s.cfg.MaxNumSeqs {
			break
		}
		if q.state == StateWaiting {
			if s.iter < q.request.ArrivalStep {
				continue
			}
			reserved := s.unscheduledActivePrefills(prefills, q, scheduled)
			if activeCount >= s.cfg.MaxNumSeqs ||
				len(plan.Items)+reserved >= s.cfg.MaxNumSeqs {
				continue
			}
			if s.prefillLeader != nil {
				leaderNeed := blocksForTokens(
					s.prefillLeader.contextTokens(),
					s.cfg.BlockSizeTokens,
				) - s.prefillLeader.blocks
				if s.freeBlocks() < leaderNeed+1 {
					continue
				}
			}
		}
		if plan.UsedTokens >= s.cfg.MaxNumBatchedTokens {
			break
		}

		contextTokens := q.contextTokens()
		remaining := contextTokens - q.kvTokens
		if remaining <= 0 {
			if q.state == StatePrefill {
				q.state = StateDecode
			}
			continue
		}

		admitted := false
		needForOne := blocksForTokens(q.kvTokens+1, s.cfg.BlockSizeTokens) - q.blocks
		if needForOne > s.freeBlocks() {
			if s.prefillLeader != nil && q != s.prefillLeader {
				continue
			}
			victim := s.chooseVictim(q, scheduled)
			fallback := false
			if victim == nil && q.state != StateWaiting && len(plan.Items) == 0 {
				victim = s.chooseFallbackVictim(q, scheduled)
				fallback = victim != nil
			}
			if victim != nil {
				reason := "prefill KV demand"
				if fallback {
					reason = "prefill KV demand (liveness fallback)"
				}
				if s.preempt(victim, q.request.ID, reason, &plan) {
					activeCount--
				}
			}
			if blocksForTokens(q.kvTokens+1, s.cfg.BlockSizeTokens)-q.blocks > s.freeBlocks() {
				continue
			}
			if s.prefillLeader == nil {
				s.prefillLeader = q
			}
			if q.state == StateWaiting {
				s.admit(q, &activeCount)
				admitted = true
			}
		}

		tokensByKV := q.blocks*s.cfg.BlockSizeTokens - q.kvTokens
		if s.prefillLeader == nil || q == s.prefillLeader {
			tokensByKV += s.freeBlocks() * s.cfg.BlockSizeTokens
		}
		chunk := remaining
		if available := s.cfg.MaxNumBatchedTokens - plan.UsedTokens; chunk > available {
			chunk = available
		}
		if chunk > tokensByKV {
			chunk = tokensByKV
		}
		if s.cfg.MaxPrefillChunkTokens > 0 && chunk > s.cfg.MaxPrefillChunkTokens {
			chunk = s.cfg.MaxPrefillChunkTokens
		}
		if chunk <= 0 {
			continue
		}

		if q.state == StateWaiting && !admitted {
			s.admit(q, &activeCount)
		}

		need := blocksForTokens(q.kvTokens+chunk, s.cfg.BlockSizeTokens) - q.blocks
		if err := s.reserve(q, need, "prefill chunk", &plan); err != nil {
			return StepPlan{}, err
		}

		start := q.kvTokens
		q.kvTokens += chunk
		q.lastScheduled = s.iter
		scheduled[q.request.ID] = true
		complete := q.kvTokens == contextTokens
		if complete {
			q.state = StateDecode
		} else {
			q.state = StatePrefill
		}

		plan.Items = append(plan.Items, BatchItem{
			RequestID:            q.request.ID,
			Phase:                PhasePrefill,
			Priority:             q.request.Priority,
			StartToken:           start,
			NumTokens:            chunk,
			ContextTokens:        contextTokens,
			PrefillOffsetAfter:   q.kvTokens,
			IsLastPrefillChunk:   complete,
			KVBlocksAdded:        need,
			KVBlocksAfter:        q.blocks,
			GeneratedTokensAfter: q.generated,
		})
		plan.UsedTokens += chunk
		s.stats.PrefillTokens += int64(chunk)
		if q == s.prefillLeader && complete {
			s.prefillLeader = nil
			break
		}
	}

	if plan.UsedTokens > s.cfg.MaxNumBatchedTokens {
		return StepPlan{}, fmt.Errorf(
			"scheduler: internal token budget violation: used %d, limit %d",
			plan.UsedTokens,
			s.cfg.MaxNumBatchedTokens,
		)
	}
	plan.UsedSeqs = len(plan.Items)
	if plan.UsedSeqs > s.cfg.MaxNumSeqs {
		ids := make([]string, 0, len(plan.Items))
		for _, item := range plan.Items {
			ids = append(ids, item.RequestID)
		}
		return StepPlan{}, fmt.Errorf(
			"scheduler: internal sequence limit violation: used %d, limit %d, items %v",
			plan.UsedSeqs,
			s.cfg.MaxNumSeqs,
			ids,
		)
	}
	if s.blocks > s.cfg.KVBlockCapacity {
		return StepPlan{}, fmt.Errorf(
			"scheduler: internal KV capacity violation: %d blocks, capacity %d",
			s.blocks,
			s.cfg.KVBlockCapacity,
		)
	}

	plan.AllocatedBlocks = s.blocks
	s.iter++
	s.stats.Iterations++
	return plan, nil
}

func (s *Scheduler) activeCount() int {
	count := 0
	for _, q := range s.seqs {
		if q.active() {
			count++
		}
	}
	return count
}

func (s *Scheduler) decodes() []*sequence {
	result := make([]*sequence, 0)
	for _, q := range s.seqs {
		if q.state == StateDecode {
			result = append(result, q)
		}
	}
	return result
}

func (s *Scheduler) prefillCandidates() []*sequence {
	result := make([]*sequence, 0)
	for _, q := range s.seqs {
		switch q.state {
		case StatePrefill:
			result = append(result, q)
		case StateWaiting:
			if s.iter >= q.request.ArrivalStep {
				result = append(result, q)
			}
		}
	}
	return result
}

func (s *Scheduler) admit(q *sequence, activeCount *int) {
	q.state = StatePrefill
	q.admittedStep = s.iter
	q.waitSince = -1
	(*activeCount)++
}

func (s *Scheduler) unscheduledActivePrefills(
	candidates []*sequence,
	current *sequence,
	scheduled map[string]bool,
) int {
	count := 0
	for _, q := range candidates {
		if q == current || q.state != StatePrefill || scheduled[q.request.ID] {
			continue
		}
		if q.preemptedAt == s.iter {
			continue
		}
		count++
	}
	return count
}

func decodeOrder(a, b *sequence) bool {
	if a.request.Priority != b.request.Priority {
		return a.request.Priority > b.request.Priority
	}
	if a.lastScheduled != b.lastScheduled {
		return a.lastScheduled < b.lastScheduled
	}
	if a.request.ArrivalStep != b.request.ArrivalStep {
		return a.request.ArrivalStep < b.request.ArrivalStep
	}
	return a.seqNo < b.seqNo
}

func (s *Scheduler) prefillOrder(a, b *sequence) bool {
	aPriority, aWaiting := s.candidatePriority(a)
	bPriority, bWaiting := s.candidatePriority(b)
	if aPriority != bPriority {
		return aPriority > bPriority
	}
	if aWaiting != bWaiting {
		return !aWaiting
	}
	if aWaiting && a.waitSince != b.waitSince {
		return a.waitSince < b.waitSince
	}
	if a.request.ArrivalStep != b.request.ArrivalStep {
		return a.request.ArrivalStep < b.request.ArrivalStep
	}
	return a.seqNo < b.seqNo
}

func (s *Scheduler) candidatePriority(q *sequence) (int64, bool) {
	if q.state != StateWaiting {
		return int64(q.request.Priority), false
	}
	waitSteps := s.iter - q.waitSince
	if waitSteps < 0 {
		waitSteps = 0
	}
	boost := int64(0)
	if s.cfg.AgingInterval > 0 {
		boost = waitSteps / s.cfg.AgingInterval
	}
	return saturatingPriority(q.request.Priority, boost), true
}

func (s *Scheduler) freeBlocks() int {
	return s.cfg.KVBlockCapacity - s.blocks
}

func (s *Scheduler) reserve(q *sequence, delta int, reason string, plan *StepPlan) error {
	if delta < 0 {
		return fmt.Errorf("scheduler: negative reservation for %q", q.request.ID)
	}
	if delta == 0 {
		return nil
	}
	if delta > s.freeBlocks() {
		return fmt.Errorf(
			"scheduler: KV capacity exceeded reserving %d blocks for %q",
			delta,
			q.request.ID,
		)
	}
	totalBefore := s.blocks
	requestBefore := q.blocks
	q.blocks += delta
	s.blocks += delta
	plan.Reservations = append(plan.Reservations, KVReservation{
		RequestID:           q.request.ID,
		Action:              ReservationReserve,
		Reason:              reason,
		DeltaBlocks:         delta,
		TotalBlocksBefore:   totalBefore,
		TotalBlocksAfter:    s.blocks,
		RequestBlocksBefore: requestBefore,
		RequestBlocksAfter:  q.blocks,
	})
	if s.blocks > s.stats.PeakAllocatedBlocks {
		s.stats.PeakAllocatedBlocks = s.blocks
	}
	return nil
}

func (s *Scheduler) releaseAll(q *sequence, action ReservationAction, reason string, plan *StepPlan) {
	released := q.blocks
	if released == 0 {
		q.blocks = 0
		return
	}
	totalBefore := s.blocks
	requestBefore := q.blocks
	q.blocks = 0
	s.blocks -= released
	plan.Reservations = append(plan.Reservations, KVReservation{
		RequestID:           q.request.ID,
		Action:              action,
		Reason:              reason,
		DeltaBlocks:         -released,
		TotalBlocksBefore:   totalBefore,
		TotalBlocksAfter:    s.blocks,
		RequestBlocksBefore: requestBefore,
		RequestBlocksAfter:  0,
	})
}

func (s *Scheduler) finish(q *sequence, plan *StepPlan) {
	s.releaseAll(q, ReservationRelease, "sequence finished", plan)
	q.state = StateFinished
	q.waitSince = -1
	s.stats.Finished++
	plan.Finished = append(plan.Finished, q.request.ID)
}

func (s *Scheduler) chooseVictim(candidate *sequence, scheduled map[string]bool) *sequence {
	var best *sequence
	for _, victim := range s.seqs {
		if victim == candidate || !victim.active() || victim.blocks == 0 {
			continue
		}
		if scheduled[victim.request.ID] {
			continue
		}
		if candidate.state != StateDecode &&
			victim.state == StateDecode &&
			!s.cfg.PreemptDecodesForPrefill {
			continue
		}
		if !canPreempt(candidate, victim) {
			continue
		}
		if best == nil || s.betterVictim(victim, best) {
			best = victim
		}
	}
	return best
}

func (s *Scheduler) chooseFallbackVictim(candidate *sequence, scheduled map[string]bool) *sequence {
	var best *sequence
	for _, victim := range s.seqs {
		if victim == candidate || !victim.active() || victim.blocks == 0 {
			continue
		}
		if scheduled[victim.request.ID] {
			continue
		}
		if best == nil || s.betterVictim(victim, best) {
			best = victim
		}
	}
	return best
}

func canPreempt(candidate, victim *sequence) bool {
	if victim.request.Priority < candidate.request.Priority {
		return true
	}
	if victim.request.Priority > candidate.request.Priority {
		return false
	}
	return victim.seqNo > candidate.seqNo
}

func (s *Scheduler) betterVictim(a, b *sequence) bool {
	switch s.cfg.PreemptionPolicy {
	case PreemptNewest:
		if a.seqNo != b.seqNo {
			return a.seqNo > b.seqNo
		}
		return a.request.ID < b.request.ID
	default:
		if a.request.Priority != b.request.Priority {
			return a.request.Priority < b.request.Priority
		}
		if a.seqNo != b.seqNo {
			return a.seqNo > b.seqNo
		}
		return a.request.ID < b.request.ID
	}
}

func (s *Scheduler) preempt(victim *sequence, forRequestID, reason string, plan *StepPlan) bool {
	wasActive := victim.active()
	released := victim.blocks
	s.releaseAll(victim, ReservationPreempt, reason, plan)
	if s.prefillLeader == victim {
		s.prefillLeader = nil
	}
	victim.state = StateWaiting
	victim.kvTokens = 0
	victim.waitSince = s.iter
	victim.admittedStep = -1
	victim.preemptedAt = s.iter
	victim.preemptions++
	s.stats.Preemptions++
	plan.Preemptions = append(plan.Preemptions, Preemption{
		RequestID:      victim.request.ID,
		ForRequestID:   forRequestID,
		Reason:         reason,
		ReleasedBlocks: released,
	})
	return wasActive
}

// Requests returns request snapshots in submission order.
func (s *Scheduler) Requests() []RequestState {
	result := make([]RequestState, 0, len(s.seqs))
	for _, q := range s.seqs {
		result = append(result, s.requestState(q))
	}
	return result
}

// Request returns one request snapshot.
func (s *Scheduler) Request(id string) (RequestState, bool) {
	q, ok := s.byID[id]
	if !ok {
		return RequestState{}, false
	}
	return s.requestState(q), true
}

func (s *Scheduler) requestState(q *sequence) RequestState {
	contextTokens := q.contextTokens()
	remaining := contextTokens - q.kvTokens
	if remaining < 0 {
		remaining = 0
	}
	state := q.state
	waitSteps := int64(0)
	effective := int64(q.request.Priority)
	if state == StateWaiting {
		if s.iter > q.waitSince {
			waitSteps = s.iter - q.waitSince
		}
		effective, _ = s.candidatePriority(q)
	}
	if state == StateFinished {
		remaining = 0
	}
	return RequestState{
		ID:                q.request.ID,
		Priority:          q.request.Priority,
		EffectivePriority: effective,
		ArrivalStep:       q.request.ArrivalStep,
		State:             state,
		PromptTokens:      q.request.PromptTokens,
		MaxNewTokens:      q.request.MaxNewTokens,
		GeneratedTokens:   q.generated,
		ContextTokens:     contextTokens,
		PrefillOffset:     q.kvTokens,
		PrefillRemaining:  remaining,
		KVTokens:          q.kvTokens,
		KVBlocks:          q.blocks,
		Preemptions:       q.preemptions,
		WaitSteps:         waitSteps,
		AdmittedStep:      q.admittedStep,
		LastScheduledStep: q.lastScheduled,
	}
}

// Snapshot returns scheduler-wide state between iterations.
func (s *Scheduler) Snapshot() Snapshot {
	return Snapshot{
		Iteration:       s.iter,
		AllocatedBlocks: s.blocks,
		FreeBlocks:      s.freeBlocks(),
		Requests:        s.Requests(),
		Stats:           s.stats,
	}
}

// Stats returns cumulative scheduler counters.
func (s *Scheduler) Stats() Stats {
	return s.stats
}

// Done reports whether every submitted request has finished.
func (s *Scheduler) Done() bool {
	for _, q := range s.seqs {
		if q.state != StateFinished {
			return false
		}
	}
	return true
}

// Pending returns the number of unfinished requests.
func (s *Scheduler) Pending() int {
	count := 0
	for _, q := range s.seqs {
		if q.state != StateFinished {
			count++
		}
	}
	return count
}

// Run executes at most maxIterations steps. A non-positive limit runs until all
// requests finish.
func (s *Scheduler) Run(maxIterations int) ([]StepPlan, error) {
	if maxIterations < 0 {
		return nil, fmt.Errorf("scheduler: maxIterations cannot be negative")
	}
	plans := make([]StepPlan, 0)
	for !s.Done() {
		if maxIterations > 0 && len(plans) >= maxIterations {
			return plans, fmt.Errorf(
				"scheduler: iteration limit %d reached with %d pending requests",
				maxIterations,
				s.Pending(),
			)
		}
		plan, err := s.Step()
		if err != nil {
			return plans, err
		}
		plans = append(plans, plan)
	}
	return plans, nil
}
