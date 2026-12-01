package rendezvous

import (
	"context"
	"fmt"
	"sort"
	"sync"
	"time"
)

// JoinRequest registers a node with the current rendezvous round.
type JoinRequest struct {
	NodeID    string
	SessionID string
}

// HeartbeatRequest carries the round generation the sender believes it belongs
// to. Heartbeats for superseded rounds are rejected with ErrStaleRound.
type HeartbeatRequest struct {
	NodeID    string
	RoundID   uint64
	SessionID string
}

// LeaveRequest asks for a graceful departure from the governing view.
type LeaveRequest struct {
	NodeID  string
	RoundID uint64
}

// GradientCommit is a generation-fenced gradient submission for one rank and
// global training step.
type GradientCommit struct {
	RoundID  uint64
	NodeID   string
	Rank     int
	Step     int64
	Checksum string
}

// GradientResult reports the barrier state after a commit.
type GradientResult struct {
	Step      int64
	RoundID   uint64
	Received  int
	WorldSize int
	Complete  bool
	Ranks     []int
}

// round is the internal mutable state of one rendezvous generation.
type round struct {
	id           uint64
	parent       uint64
	change       ChangeKind
	openedAt     time.Time
	minReachedAt time.Time
	closed       bool
	reason       CloseReason
	closedAt     time.Time
	members      map[string]*NodeInfo
	order        []string
	joinSeq      uint64
	view         *View
	done         chan struct{}
}

// JoinHandle is returned by Join and lets the caller wait for the round that
// accepted its registration to close into a View.
type JoinHandle struct {
	coordinator *Coordinator
	roundID     uint64
	nodeID      string
	done        <-chan struct{}
}

// RoundID is the rendezvous generation this handle is waiting on.
func (h *JoinHandle) RoundID() uint64 { return h.roundID }

// NodeID is the joining node.
func (h *JoinHandle) NodeID() string { return h.nodeID }

// Wait blocks until the round closes and returns the consensus View containing
// the joining node. It returns ctx.Err() if ctx is canceled or
// ErrCoordinatorClosed if the coordinator is shut down.
func (h *JoinHandle) Wait(ctx context.Context) (*View, error) {
	select {
	case <-h.done:
		view := h.coordinator.viewOf(h.roundID)
		if view == nil {
			return nil, ErrCoordinatorClosed
		}
		return view, nil
	case <-ctx.Done():
		return nil, ctx.Err()
	case <-h.coordinator.stopCh:
		return nil, ErrCoordinatorClosed
	}
}

// Coordinator is the elastic rendezvous and training-fencing coordinator.
// All methods are safe for concurrent use.
type Coordinator struct {
	cfg   Config
	clock Clock

	mu          sync.Mutex
	nextRoundID uint64
	forming     *round
	active      *View
	activeRound *round
	rounds      map[uint64]*round
	views       []*View
	eventLog    []Event
	pending     []Event

	stopped bool
	stopCh  chan struct{}
	wg      sync.WaitGroup

	ckpt *CheckpointManager

	// gradient commits keyed by global step -> round -> rank.
	gradient map[int64]map[uint64]map[int]GradientCommit
}

// NewCoordinator constructs a coordinator and starts its background
// reconciliation loop. The caller must call Close to release the loop.
func NewCoordinator(cfg Config) (*Coordinator, error) {
	cfg = cfg.withDefaults()
	if err := cfg.validate(); err != nil {
		return nil, err
	}
	c := &Coordinator{
		cfg:      cfg,
		clock:    cfg.Clock,
		rounds:   make(map[uint64]*round),
		stopCh:   make(chan struct{}),
		gradient: make(map[int64]map[uint64]map[int]GradientCommit),
	}
	if cfg.Checkpoints != nil {
		c.ckpt = cfg.Checkpoints
	} else {
		c.ckpt = NewCheckpointManager(cfg.ShardStore, cfg.Clock)
	}
	previousValidCallback := c.ckpt.OnStepValid
	c.ckpt.OnStepValid = func(step *CheckpointStep) {
		if previousValidCallback != nil {
			previousValidCallback(step)
		}
		c.mu.Lock()
		c.emitLocked(Event{Type: EvCheckpointValid, Step: step.Step, Detail: fmt.Sprintf("worldSize=%d shards=%d", step.WorldSize, len(step.Shards))})
		c.mu.Unlock()
		c.flushEvents()
	}
	c.wg.Add(1)
	go c.sweepLoop()
	return c, nil
}

// Checkpoints returns the coordinated sharded checkpoint manager.
func (c *Coordinator) Checkpoints() *CheckpointManager { return c.ckpt }

// Close stops the reconciliation loop and unblocks pending JoinHandle waits.
// It is idempotent.
func (c *Coordinator) Close() error {
	c.mu.Lock()
	if c.stopped {
		c.mu.Unlock()
		return nil
	}
	c.stopped = true
	close(c.stopCh)
	c.mu.Unlock()
	c.wg.Wait()
	c.flushEvents()
	return nil
}

// Join registers nodeID with the current open round, opening the first round
// lazily or a new epoch when the previous view is already governing. A node
// that receives a fencing error from Heartbeat/Commit should call Join again
// to participate in the next epoch.
func (c *Coordinator) Join(_ context.Context, req JoinRequest) (*JoinHandle, error) {
	if req.NodeID == "" {
		return nil, fmt.Errorf("%w: NodeID is empty", ErrInvalidRequest)
	}
	c.mu.Lock()
	defer func() {
		c.mu.Unlock()
		c.flushEvents()
	}()
	if c.stopped {
		return nil, ErrCoordinatorClosed
	}

	r := c.forming
	if r == nil {
		change := ChangeInitial
		var parent uint64
		if c.active != nil {
			change = ChangeJoin
			parent = c.active.RoundID
			c.emitLocked(Event{
				Type:    EvViewFenced,
				RoundID: c.active.RoundID,
				Detail:  "new rendezvous epoch opened by join",
			})
		}
		r = c.newRoundLocked(change, parent)
		c.forming = r
	}

	now := c.clock.Now()
	member, exists := r.members[req.NodeID]
	if !exists {
		r.joinSeq++
		member = &NodeInfo{
			NodeID:    req.NodeID,
			SessionID: req.SessionID,
			JoinSeq:   r.joinSeq,
			JoinedAt:  now,
			LastSeen:  now,
		}
		r.members[req.NodeID] = member
		r.order = append(r.order, req.NodeID)
		c.emitLocked(Event{
			Type:    EvNodeJoined,
			RoundID: r.id,
			NodeID:  req.NodeID,
			Detail:  fmt.Sprintf("join_seq=%d", r.joinSeq),
		})
	} else {
		if req.SessionID != "" {
			member.SessionID = req.SessionID
		}
		member.LastSeen = now
	}

	c.maybeCloseLocked(now)
	return &JoinHandle{coordinator: c, roundID: r.id, nodeID: req.NodeID, done: r.done}, nil
}

// Heartbeat refreshes liveness for a member of the referenced round. A
// heartbeat from an expired or fenced round is rejected with ErrStaleRound so
// that late arrivals from dead generations cannot mutate current membership.
func (c *Coordinator) Heartbeat(req HeartbeatRequest) error {
	if req.NodeID == "" {
		return fmt.Errorf("%w: NodeID is empty", ErrInvalidRequest)
	}
	c.mu.Lock()
	defer func() {
		c.mu.Unlock()
		c.flushEvents()
	}()
	if c.stopped {
		return ErrCoordinatorClosed
	}

	r := c.rounds[req.RoundID]
	if r == nil {
		c.emitLocked(Event{Type: EvHeartbeatRejected, RoundID: req.RoundID, NodeID: req.NodeID, Detail: "unknown round"})
		return c.fenceErrorLocked(req.RoundID, "unknown round")
	}
	member := r.members[req.NodeID]
	if member == nil {
		return fmt.Errorf("%w: node %q is not a member of round %d", ErrNodeNotMember, req.NodeID, req.RoundID)
	}
	now := c.clock.Now()
	member.LastSeen = now
	if req.SessionID != "" {
		member.SessionID = req.SessionID
	}

	if r.closed && c.active != nil && req.RoundID != c.active.RoundID {
		c.emitLocked(Event{Type: EvHeartbeatRejected, RoundID: req.RoundID, NodeID: req.NodeID, Detail: "expired round"})
		return c.fenceErrorLocked(req.RoundID, "round closed and superseded")
	}
	if c.active != nil && req.RoundID == c.active.RoundID && c.forming != nil {
		c.emitLocked(Event{Type: EvHeartbeatRejected, RoundID: req.RoundID, NodeID: req.NodeID, Detail: "active view fenced by newer epoch"})
		return c.fenceErrorLocked(req.RoundID, "governing view superseded by a newer round")
	}
	return nil
}

// Leave performs a graceful departure. If the node belongs to the governing
// view, the current view is fenced and a new round is opened for the
// remaining members. A leave referencing an expired round is a fencing error.
func (c *Coordinator) Leave(req LeaveRequest) error {
	if req.NodeID == "" {
		return fmt.Errorf("%w: NodeID is empty", ErrInvalidRequest)
	}
	c.mu.Lock()
	defer func() {
		c.mu.Unlock()
		c.flushEvents()
	}()
	if c.stopped {
		return ErrCoordinatorClosed
	}

	if c.active != nil && req.RoundID == c.active.RoundID && c.forming == nil {
		if _, ok := c.active.RankOf(req.NodeID); !ok {
			return fmt.Errorf("%w: node %q in round %d", ErrNodeNotMember, req.NodeID, req.RoundID)
		}
		c.emitLocked(Event{Type: EvNodeLeft, RoundID: req.RoundID, NodeID: req.NodeID, Detail: "graceful leave"})
		r := c.newRoundLocked(ChangeLeave, c.active.RoundID)
		c.forming = r
		c.emitLocked(Event{Type: EvViewFenced, RoundID: req.RoundID, Detail: "graceful leave opens new epoch"})
		return nil
	}

	if c.forming != nil && req.RoundID == c.forming.id {
		if _, ok := c.forming.members[req.NodeID]; !ok {
			return fmt.Errorf("%w: node %q in forming round %d", ErrNodeNotMember, req.NodeID, req.RoundID)
		}
		delete(c.forming.members, req.NodeID)
		next := c.forming.order[:0]
		for _, id := range c.forming.order {
			if id != req.NodeID {
				next = append(next, id)
			}
		}
		c.forming.order = next
		c.emitLocked(Event{Type: EvNodeLeft, RoundID: c.forming.id, NodeID: req.NodeID, Detail: "withdrew before closure"})
		c.maybeCloseLocked(c.clock.Now())
		return nil
	}

	c.emitLocked(Event{Type: EvHeartbeatRejected, RoundID: req.RoundID, NodeID: req.NodeID, Detail: "leave on non-governing round"})
	return c.fenceErrorLocked(req.RoundID, "leave references a non-governing round")
}

// EvictNode forcibly removes a node from the governing view (administrative
// scale-in or partition decision) and opens a new rendezvous epoch.
func (c *Coordinator) EvictNode(nodeID string) error {
	if nodeID == "" {
		return fmt.Errorf("%w: NodeID is empty", ErrInvalidRequest)
	}
	c.mu.Lock()
	defer func() {
		c.mu.Unlock()
		c.flushEvents()
	}()
	if c.stopped {
		return ErrCoordinatorClosed
	}
	if c.active == nil || c.forming != nil {
		return fmt.Errorf("%w: no single governing view to evict from", ErrRoundNotActive)
	}
	if _, ok := c.active.RankOf(nodeID); !ok {
		return fmt.Errorf("%w: node %q in round %d", ErrNodeNotMember, nodeID, c.active.RoundID)
	}
	c.emitLocked(Event{Type: EvNodeLeft, RoundID: c.active.RoundID, NodeID: nodeID, Detail: "evicted"})
	r := c.newRoundLocked(ChangeScale, c.active.RoundID)
	c.forming = r
	c.emitLocked(Event{Type: EvViewFenced, RoundID: c.active.RoundID, Detail: "eviction opens new epoch"})
	return nil
}

// CommitGradients validates generation and rank ownership before recording a
// gradient submission. Stale-round and foreign-rank commits are rejected and
// never enter the step barrier.
func (c *Coordinator) CommitGradients(req GradientCommit) (GradientResult, error) {
	c.mu.Lock()
	defer func() {
		c.mu.Unlock()
		c.flushEvents()
	}()
	if c.stopped {
		return GradientResult{}, ErrCoordinatorClosed
	}

	if c.active == nil || req.RoundID != c.active.RoundID || c.forming != nil {
		c.emitLocked(Event{Type: EvCommitRejected, RoundID: req.RoundID, NodeID: req.NodeID, Step: req.Step, Detail: "generation fence"})
		return GradientResult{}, c.fenceErrorLocked(req.RoundID, "gradient commit outside the governing view")
	}
	view := c.active
	if req.Rank < 0 || req.Rank >= view.WorldSize {
		return GradientResult{}, fmt.Errorf("%w: rank %d outside [0,%d)", ErrInvalidRank, req.Rank, view.WorldSize)
	}
	if view.Nodes[req.Rank].NodeID != req.NodeID {
		return GradientResult{}, fmt.Errorf("%w: rank %d belongs to %q, request from %q", ErrRankMismatch, req.Rank, view.Nodes[req.Rank].NodeID, req.NodeID)
	}

	byStep := c.gradient[req.Step]
	if byStep == nil {
		byStep = make(map[uint64]map[int]GradientCommit)
		c.gradient[req.Step] = byStep
	}
	byRound := byStep[req.RoundID]
	if byRound == nil {
		byRound = make(map[int]GradientCommit)
		byStep[req.RoundID] = byRound
	}
	byRound[req.Rank] = req

	ranks := make([]int, 0, len(byRound))
	for rank := range byRound {
		ranks = append(ranks, rank)
	}
	sort.Ints(ranks)
	result := GradientResult{
		Step:      req.Step,
		RoundID:   req.RoundID,
		Received:  len(byRound),
		WorldSize: view.WorldSize,
		Complete:  len(byRound) == view.WorldSize,
		Ranks:     ranks,
	}
	if result.Complete {
		c.emitLocked(Event{Type: EvGradientComplete, RoundID: req.RoundID, Step: req.Step})
	}
	return result, nil
}

// GradientRanks returns the ranks that have committed the given step in the
// given round.
func (c *Coordinator) GradientRanks(step int64, roundID uint64) []int {
	c.mu.Lock()
	defer c.mu.Unlock()
	byStep := c.gradient[step]
	if byStep == nil {
		return nil
	}
	byRound := byStep[roundID]
	ranks := make([]int, 0, len(byRound))
	for rank := range byRound {
		ranks = append(ranks, rank)
	}
	sort.Ints(ranks)
	return ranks
}

// CurrentView returns the latest closed consensus view. When a newer epoch is
// forming the returned view is the last governing view and is fenced; use
// GoverningView to distinguish the two states.
func (c *Coordinator) CurrentView() *View {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.active
}

// GoverningView returns the active view only while no replacement epoch is
// open; the second return is false during re-rendezvous or before the first
// closure.
func (c *Coordinator) GoverningView() (*View, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.active == nil || c.forming != nil {
		return nil, false
	}
	return c.active, true
}

// Views returns all closed views in monotonic round order.
func (c *Coordinator) Views() []*View {
	c.mu.Lock()
	defer c.mu.Unlock()
	return append([]*View(nil), c.views...)
}

// View returns the closed view for a round.
func (c *Coordinator) View(roundID uint64) (*View, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	r := c.rounds[roundID]
	if r == nil || r.view == nil {
		return nil, false
	}
	return r.view, true
}

// EventLog returns a copy of all lifecycle events emitted so far.
func (c *Coordinator) EventLog() []Event {
	c.mu.Lock()
	defer c.mu.Unlock()
	return append([]Event(nil), c.eventLog...)
}

// Stats returns a point-in-time summary.
func (c *Coordinator) Stats() CoordinatorStats {
	c.mu.Lock()
	defer c.mu.Unlock()
	stats := CoordinatorStats{
		NextRoundID:   c.nextRoundID,
		ClosedViews:   len(c.views),
		HasActiveView: c.active != nil,
		EventCount:    len(c.eventLog),
		LatestStep:    c.ckpt.LatestValidStep(),
	}
	if c.forming != nil {
		stats.FormingRound = c.forming.id
	}
	return stats
}

func (c *Coordinator) viewOf(roundID uint64) *View {
	c.mu.Lock()
	defer c.mu.Unlock()
	if r := c.rounds[roundID]; r != nil {
		return r.view
	}
	return nil
}

func (c *Coordinator) newRoundLocked(change ChangeKind, parent uint64) *round {
	c.nextRoundID++
	r := &round{
		id:       c.nextRoundID,
		parent:   parent,
		change:   change,
		openedAt: c.clock.Now(),
		members:  make(map[string]*NodeInfo),
		done:     make(chan struct{}),
	}
	c.rounds[r.id] = r
	c.emitLocked(Event{Type: EvRoundOpened, RoundID: r.id, Detail: string(change)})
	return r
}

// maybeCloseLocked applies the atomic closure policy. The caller holds c.mu.
func (c *Coordinator) maybeCloseLocked(now time.Time) {
	r := c.forming
	if r == nil || r.closed {
		return
	}
	memberCount := len(r.members)
	if memberCount < c.cfg.MinNodes {
		return
	}
	if r.minReachedAt.IsZero() {
		r.minReachedAt = now
	}
	deadline := r.minReachedAt.Add(c.cfg.JoinTimeout)
	if memberCount >= c.cfg.MaxNodes {
		c.closeRoundLocked(r, CloseMaxNodes, now)
		return
	}
	if !now.Before(deadline) {
		c.closeRoundLocked(r, CloseJoinTimeout, now)
	}
}

// closeRoundLocked assigns ranks, publishes the immutable View and wakes all
// join waiters. The caller holds c.mu.
func (c *Coordinator) closeRoundLocked(r *round, reason CloseReason, now time.Time) {
	nodes := c.cfg.AssignRanks(r.members)
	r.closed = true
	r.reason = reason
	r.closedAt = now
	for i := range nodes {
		nodes[i].Rank = i
	}
	for _, node := range nodes {
		if member := r.members[node.NodeID]; member != nil {
			member.Rank = node.Rank
			member.LastSeen = now
		}
	}
	view := &View{
		RoundID:       r.id,
		ParentRoundID: r.parent,
		Change:        r.change,
		Reason:        reason,
		WorldSize:     len(nodes),
		MinNodes:      c.cfg.MinNodes,
		MaxNodes:      c.cfg.MaxNodes,
		OpenedAt:      r.openedAt,
		ClosedAt:      now,
		Nodes:         nodes,
	}
	r.view = view
	c.views = append(c.views, view)
	c.active = view
	c.activeRound = r
	c.forming = nil
	close(r.done)
	c.emitLocked(Event{Type: EvRoundClosed, RoundID: r.id, View: view, Detail: fmt.Sprintf("reason=%s size=%d", reason, view.WorldSize)})
}

// reconcileLocked runs periodic closure and failure detection. The caller
// holds c.mu.
func (c *Coordinator) reconcileLocked(now time.Time) {
	if c.stopped {
		return
	}
	c.maybeCloseLocked(now)

	// Liveness sweep over the governing view.
	if c.active != nil && c.forming == nil && c.activeRound != nil {
		var dead []string
		for id, member := range c.activeRound.members {
			if now.Sub(member.LastSeen) > c.cfg.HeartbeatTimeout {
				dead = append(dead, id)
			}
		}
		if len(dead) == 0 {
			return
		}
		sort.Strings(dead)
		for _, id := range dead {
			c.emitLocked(Event{Type: EvNodeFailed, RoundID: c.active.RoundID, NodeID: id, Detail: fmt.Sprintf("heartbeat timeout after %s", c.cfg.HeartbeatTimeout)})
		}
		r := c.newRoundLocked(ChangeFailure, c.active.RoundID)
		c.forming = r
		c.emitLocked(Event{
			Type:    EvViewFenced,
			RoundID: c.active.RoundID,
			Detail:  fmt.Sprintf("failed nodes: %v", dead),
		})
	}
}

func (c *Coordinator) sweepLoop() {
	defer c.wg.Done()
	ticker := time.NewTicker(c.cfg.SweepInterval)
	defer ticker.Stop()
	for {
		select {
		case <-c.stopCh:
			return
		case <-ticker.C:
			c.mu.Lock()
			c.reconcileLocked(c.clock.Now())
			c.mu.Unlock()
			c.flushEvents()
		}
	}
}

func (c *Coordinator) fenceErrorLocked(oldRound uint64, why string) error {
	current := uint64(0)
	switch {
	case c.forming != nil:
		current = c.forming.id
	case c.active != nil:
		current = c.active.RoundID
	}
	return fmt.Errorf("%w: round %d rejected (%s); current round %d", ErrStaleRound, oldRound, why, current)
}

func (c *Coordinator) emitLocked(ev Event) {
	if ev.Time.IsZero() {
		ev.Time = c.clock.Now()
	}
	c.eventLog = append(c.eventLog, ev)
	c.pending = append(c.pending, ev)
}

func (c *Coordinator) flushEvents() {
	handler := c.cfg.EventHandler
	if handler == nil {
		return
	}
	c.mu.Lock()
	pending := c.pending
	c.pending = nil
	c.mu.Unlock()
	for _, ev := range pending {
		handler(ev)
	}
}
