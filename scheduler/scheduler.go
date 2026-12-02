package scheduler

import (
	"container/heap"
	"context"
	"fmt"
	"sort"
	"time"
)

type runtimeNode struct {
	node       Node
	timing     NodeTiming
	status     Status
	readyAt    time.Duration
	start      time.Duration
	end        time.Duration
	wait       time.Duration
	allocation Resources
	attempts   int
	reason     string
	failureErr error
}

type completionEvent struct {
	at     time.Duration
	nodeID string
	seq    int
}

type eventHeap []*completionEvent

func (h eventHeap) Len() int { return len(h) }
func (h eventHeap) Less(i, j int) bool {
	if h[i].at != h[j].at {
		return h[i].at < h[j].at
	}
	return h[i].seq < h[j].seq
}
func (h eventHeap) Swap(i, j int)   { h[i], h[j] = h[j], h[i] }
func (h *eventHeap) Push(value any) { *h = append(*h, value.(*completionEvent)) }
func (h *eventHeap) Pop() any {
	old := *h
	last := len(old) - 1
	event := old[last]
	old[last] = nil
	*h = old[:last]
	return event
}

// Scheduler is a deterministic event-driven DAG scheduling kernel. A zero
// value is not usable; create one with New.
type Scheduler struct {
	graph         *Graph
	analysis      *Analysis
	cfg           Config
	nodes         map[string]*runtimeNode
	events        eventHeap
	eventSeq      int
	round         int
	now           time.Duration
	used          Resources
	peak          Resources
	account       ResourceAccount
	dispatches    []DispatchRecord
	dispatchOrder []string
	ledger        []LedgerEntry
	reservations  map[string]Reservation
	failedIDs     []string
	skippedIDs    []string
}

// New validates the DAG and configuration, computes CPM timing and returns a
// scheduler ready for Run.
func New(dag DAG, cfg Config) (*Scheduler, error) {
	graph, err := Validate(dag)
	if err != nil {
		return nil, err
	}

	if cfg.Policy == "" {
		cfg.Policy = PolicyFailFast
	}
	if cfg.Policy != PolicyFailFast && cfg.Policy != PolicyContinueOnUnrelated {
		return nil, fmt.Errorf("%w: unknown policy %q", ErrInvalidConfig, cfg.Policy)
	}
	if !cfg.Capacity.NonNegative() {
		return nil, fmt.Errorf("%w: capacity %s contains a negative dimension", ErrInvalidConfig, cfg.Capacity)
	}
	if cfg.StarvationThreshold < 0 {
		return nil, fmt.Errorf("%w: starvation threshold must be non-negative", ErrInvalidConfig)
	}
	if cfg.StarvationThreshold == 0 {
		cfg.StarvationThreshold = time.Second
	}

	for _, node := range dag.Nodes {
		if !node.Requirements.Fits(cfg.Capacity) {
			return nil, fmt.Errorf("%w: node %q requires %s which exceeds capacity %s",
				ErrInvalidConfig, node.ID, node.Requirements, cfg.Capacity)
		}
	}

	scheduler := &Scheduler{
		graph:        graph,
		analysis:     analyzeGraph(graph),
		cfg:          cfg,
		nodes:        make(map[string]*runtimeNode, len(graph.Nodes)),
		reservations: make(map[string]Reservation),
	}
	heap.Init(&scheduler.events)

	for _, node := range dag.Nodes {
		scheduler.nodes[node.ID] = &runtimeNode{
			node:   node,
			timing: scheduler.analysis.Timing[node.ID],
			status: StatusPending,
		}
	}

	return scheduler, nil
}

// Analysis returns the CPM analysis computed during construction.
func (s *Scheduler) Analysis() *Analysis { return s.analysis }

// UsedResources returns the resources currently held by running nodes.
func (s *Scheduler) UsedResources() Resources { return s.used }

// Run executes the deterministic scheduling pass until every node is
// succeeded, failed or skipped. Node failures are workflow outcomes and are
// returned in Report rather than as Go errors.
func (s *Scheduler) Run(ctx context.Context) (*Report, error) {
	if ctx == nil {
		ctx = context.Background()
	}
	if err := ctx.Err(); err != nil {
		return nil, err
	}

	s.scheduleRound(0)

	for s.events.Len() > 0 {
		if err := ctx.Err(); err != nil {
			return s.buildReport(RunCanceled), err
		}

		now := s.events[0].at
		for s.events.Len() > 0 && s.events[0].at == now {
			event := heap.Pop(&s.events).(*completionEvent)
			s.completeEvent(event, now)
		}
		s.now = now
		s.scheduleRound(now)
	}

	for _, node := range s.nodes {
		if node.status != StatusSucceeded && node.status != StatusFailed && node.status != StatusSkipped {
			return nil, fmt.Errorf("scheduler: node %q remains in status %q", node.node.ID, node.status)
		}
	}

	status := RunCompleted
	if len(s.failedIDs) > 0 {
		status = RunFailed
	}
	return s.buildReport(status), nil
}

func (s *Scheduler) scheduleRound(now time.Duration) {
	s.round++
	s.refreshReady(now)

	candidates := make([]*runtimeNode, 0, len(s.nodes))
	for _, node := range s.nodes {
		if node.status == StatusReady {
			candidates = append(candidates, node)
		}
	}

	sort.Slice(candidates, func(i, j int) bool {
		left := candidates[i]
		right := candidates[j]
		if left.timing.Slack != right.timing.Slack {
			return left.timing.Slack < right.timing.Slack
		}
		if left.readyAt != right.readyAt {
			return left.readyAt < right.readyAt
		}
		return left.node.ID < right.node.ID
	})

	var guard Reservation
	hasGuard := false
	for _, candidate := range candidates {
		if candidate.status != StatusReady {
			continue
		}

		requirements := candidate.node.Requirements
		if !s.used.Add(requirements).Fits(s.cfg.Capacity) {
			if !hasGuard {
				guard = s.makeReservation(candidate, now)
				s.recordReservation(guard)
				hasGuard = true
			}
			continue
		}

		if hasGuard && s.conflictsWithReservation(candidate, now, guard) {
			continue
		}

		s.dispatch(candidate, now)
	}
}

func (s *Scheduler) refreshReady(now time.Duration) {
	for _, node := range s.nodes {
		if node.status != StatusPending {
			continue
		}

		ready := true
		for _, predecessorID := range s.graph.Preds[node.node.ID] {
			predecessor := s.nodes[predecessorID]
			switch predecessor.status {
			case StatusSucceeded:
				continue
			case StatusFailed, StatusSkipped:
				s.markSkipped(node, now, fmt.Sprintf("dependency %s ended with status %s", predecessorID, predecessor.status))
				ready = false
			default:
				ready = false
			}
			if !ready {
				break
			}
		}

		if ready {
			node.status = StatusReady
			node.readyAt = now
		}
	}
}

func (s *Scheduler) dispatch(node *runtimeNode, now time.Duration) {
	node.status = StatusRunning
	node.attempts++
	node.start = now
	node.end = now + node.node.Duration
	node.wait = node.start - node.readyAt
	if node.wait < 0 {
		node.wait = 0
	}
	node.allocation = node.node.Requirements

	s.used = s.used.Add(node.allocation)
	s.account.Acquired = s.account.Acquired.Add(node.allocation)
	s.account.Current = s.used
	s.peak = maxResources(s.peak, s.used)
	s.ledger = append(s.ledger, LedgerEntry{
		Time:     now,
		NodeID:   node.node.ID,
		Kind:     "acquire",
		Resource: node.allocation,
		Balance:  s.used,
	})

	record := DispatchRecord{
		Sequence:   len(s.dispatches) + 1,
		Round:      s.round,
		Time:       now,
		NodeID:     node.node.ID,
		Slack:      node.timing.Slack,
		Wait:       node.wait,
		Allocation: node.allocation,
	}
	s.dispatches = append(s.dispatches, record)
	s.dispatchOrder = append(s.dispatchOrder, node.node.ID)

	event := &completionEvent{at: node.end, nodeID: node.node.ID, seq: s.eventSeq}
	s.eventSeq++
	heap.Push(&s.events, event)

	if s.cfg.DispatchHook != nil {
		s.cfg.DispatchHook(record)
	}
}

func (s *Scheduler) completeEvent(event *completionEvent, now time.Duration) {
	node := s.nodes[event.nodeID]
	if node == nil || node.status != StatusRunning || node.end != event.at {
		return
	}

	s.release(node)

	var failure error
	if s.cfg.Failure != nil {
		failure = s.cfg.Failure(node.node)
	}

	if failure != nil {
		node.status = StatusFailed
		node.end = now
		node.failureErr = failure
		node.reason = failure.Error()
		s.failedIDs = append(s.failedIDs, node.node.ID)
		s.propagateFailure(node, now)
		return
	}

	node.status = StatusSucceeded
	node.end = now
}

func (s *Scheduler) release(node *runtimeNode) {
	s.used = s.used.Sub(node.allocation)
	s.account.Released = s.account.Released.Add(node.allocation)
	s.account.Current = s.used
	s.ledger = append(s.ledger, LedgerEntry{
		Time:     node.end,
		NodeID:   node.node.ID,
		Kind:     "release",
		Resource: node.allocation,
		Balance:  s.used,
	})
}

func (s *Scheduler) propagateFailure(failed *runtimeNode, now time.Duration) {
	if s.cfg.Policy == PolicyFailFast {
		reason := fmt.Sprintf("fail-fast aborted workflow after %s failed: %v", failed.node.ID, failed.failureErr)
		for _, node := range s.nodes {
			if node.status == StatusPending || node.status == StatusReady {
				s.markSkipped(node, now, reason)
			}
		}
		return
	}

	reason := fmt.Sprintf("transitively unreachable after failure of %s", failed.node.ID)
	queue := append([]string(nil), s.graph.Succs[failed.node.ID]...)
	visited := map[string]bool{failed.node.ID: true}

	for len(queue) > 0 {
		id := queue[0]
		queue = queue[1:]
		if visited[id] {
			continue
		}
		visited[id] = true

		node := s.nodes[id]
		if node.status == StatusPending || node.status == StatusReady {
			s.markSkipped(node, now, reason)
		}
		queue = append(queue, s.graph.Succs[id]...)
	}
}

func (s *Scheduler) markSkipped(node *runtimeNode, now time.Duration, reason string) {
	if node.status != StatusPending && node.status != StatusReady {
		return
	}
	node.status = StatusSkipped
	node.end = now
	node.reason = reason
	s.skippedIDs = append(s.skippedIDs, node.node.ID)
}

func (s *Scheduler) makeReservation(node *runtimeNode, now time.Duration) Reservation {
	start := s.earliestFeasibleStart(node.node.Requirements, now)
	wait := now - node.readyAt
	if wait < 0 {
		wait = 0
	}
	return Reservation{
		NodeID:        node.node.ID,
		Requirements:  node.node.Requirements,
		CreatedAt:     now,
		EarliestStart: start,
		Wait:          wait,
		Starved:       wait >= s.cfg.StarvationThreshold,
	}
}

func (s *Scheduler) recordReservation(reservation Reservation) {
	if previous, ok := s.reservations[reservation.NodeID]; ok {
		reservation.CreatedAt = previous.CreatedAt
	}
	s.reservations[reservation.NodeID] = reservation
}

func (s *Scheduler) earliestFeasibleStart(requirements Resources, now time.Duration) time.Duration {
	times := []time.Duration{now}
	for _, node := range s.nodes {
		if node.status == StatusRunning && node.end > now {
			times = append(times, node.end)
		}
	}

	sort.Slice(times, func(i, j int) bool { return times[i] < times[j] })
	unique := times[:0]
	for _, at := range times {
		if len(unique) == 0 || unique[len(unique)-1] != at {
			unique = append(unique, at)
		}
	}

	for _, at := range unique {
		if s.usageAt(at).Add(requirements).Fits(s.cfg.Capacity) {
			return at
		}
	}
	return unique[len(unique)-1]
}

func (s *Scheduler) usageAt(at time.Duration) Resources {
	var used Resources
	for _, node := range s.nodes {
		if node.status == StatusRunning && node.start <= at && at < node.end {
			used = used.Add(node.allocation)
		}
	}
	return used
}

func (s *Scheduler) conflictsWithReservation(candidate *runtimeNode, now time.Duration, guard Reservation) bool {
	end := now + candidate.node.Duration
	projected := s.usageAt(guard.EarliestStart)
	if end > guard.EarliestStart {
		projected = projected.Add(candidate.node.Requirements)
	}
	return !projected.Add(guard.Requirements).Fits(s.cfg.Capacity)
}

func (s *Scheduler) buildReport(status RunStatus) *Report {
	report := &Report{
		Status:        status,
		Rounds:        s.round,
		CriticalPath:  append([]string(nil), s.analysis.CriticalPath...),
		DispatchOrder: append([]string(nil), s.dispatchOrder...),
		Dispatches:    append([]DispatchRecord(nil), s.dispatches...),
		Nodes:         make(map[string]NodeReport, len(s.nodes)),
		PeakUsage:     s.peak,
		Account:       s.account,
		Ledger:        append([]LedgerEntry(nil), s.ledger...),
		FailedNodes:   append([]string(nil), s.failedIDs...),
		SkippedNodes:  append([]string(nil), s.skippedIDs...),
	}

	for id, node := range s.nodes {
		report.Nodes[id] = NodeReport{
			ID:             node.node.ID,
			Status:         node.status,
			Slack:          node.timing.Slack,
			EarliestStart:  node.timing.EarliestStart,
			EarliestFinish: node.timing.EarliestFinish,
			LatestStart:    node.timing.LatestStart,
			LatestFinish:   node.timing.LatestFinish,
			ReadyAt:        node.readyAt,
			Start:          node.start,
			End:            node.end,
			Wait:           node.wait,
			Attempts:       node.attempts,
			Allocation:     node.allocation,
			Reason:         node.reason,
		}
		if node.end > report.Makespan {
			report.Makespan = node.end
		}
	}

	reservations := make([]Reservation, 0, len(s.reservations))
	for _, reservation := range s.reservations {
		reservations = append(reservations, reservation)
	}
	sort.Slice(reservations, func(i, j int) bool {
		if reservations[i].CreatedAt != reservations[j].CreatedAt {
			return reservations[i].CreatedAt < reservations[j].CreatedAt
		}
		return reservations[i].NodeID < reservations[j].NodeID
	})
	report.Reservations = reservations

	return report
}

func maxResources(left, right Resources) Resources {
	return Resources{
		CPU:    maxInt64(left.CPU, right.CPU),
		Memory: maxInt64(left.Memory, right.Memory),
		GPU:    maxInt64(left.GPU, right.GPU),
	}
}

func maxInt64(left, right int64) int64 {
	if left > right {
		return left
	}
	return right
}

func (r Resources) String() string {
	return fmt.Sprintf("CPU=%d Memory=%d GPU=%d", r.CPU, r.Memory, r.GPU)
}
