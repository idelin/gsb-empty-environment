package swim

import (
	"context"
	"errors"
	"math/rand"
	"sort"
	"sync"
	"time"
)

// ErrNoTransport is returned when an engine has no Transport configured.
var ErrNoTransport = errors.New("swim: no transport configured")

// Transport delivers a protocol message. The discrete simulator and the UDP
// transport both implement this interface.
type Transport interface {
	Send(msg *Message) error
}

type inboundEnvelope struct {
	msg       *Message
	arrivedAt time.Time
}

type Suspicion struct {
	Target      string
	Incarnation uint64
	StartedAt   time.Time
	Deadline    time.Time
	Timeout     time.Duration
	Confirmers  map[string]struct{}
}

type probeCycle struct {
	Seq               uint64
	Target            string
	StartedAt         time.Time
	DirectTimeout     time.Duration
	DirectResolved    bool
	IndirectSent      bool
	IndirectStartedAt time.Time
	IndirectTimeout   time.Duration
	IndirectDeadline  time.Time
	Helpers           []string
	IndirectOK        int
}

type relayState struct {
	Seq       uint64
	Origin    string
	OriginSeq uint64
	Target    string
	StartedAt time.Time
	Deadline  time.Time
}

// Engine is one embeddable SWIM + Lifeguard membership node.
//
// All mutable state is guarded by mu. The deterministic entry point is Step;
// production code can either call Step from a ticker or use Run. Incoming
// transport packets are accepted with Enqueue and drained by Step.
type Engine struct {
	cfg       Config
	clock     Clock
	rng       *rand.Rand
	mu        sync.Mutex
	transport Transport

	self    *Member
	members map[string]*Member
	queue   *BroadcastQueue
	health  *HealthScorer

	suspicions map[string]*Suspicion
	probes     map[uint64]*probeCycle
	relays     map[uint64]*relayState

	inbox []inboundEnvelope

	nextSeq      uint64
	nextRelaySeq uint64
	nextProbeAt  time.Time

	stats Stats

	eventBuffer []Event
}

// New creates an engine and applies default configuration.
func New(cfg Config) (*Engine, error) {
	if err := cfg.withDefaults(); err != nil {
		return nil, err
	}
	now := cfg.Clock.Now()
	self := &Member{
		ID:          cfg.SelfID,
		Addr:        cfg.Address,
		Incarnation: cfg.Incarnation,
		State:       StateAlive,
		LastContact: now,
	}
	engine := &Engine{
		cfg:         cfg,
		clock:       cfg.Clock,
		rng:         cfg.RNG,
		self:        self,
		members:     map[string]*Member{cfg.SelfID: self},
		queue:       NewBroadcastQueue(cfg.BroadcastLambda, cfg.BroadcastLogBase, cfg.PiggybackBatch),
		health:      NewHealthScorer(cfg.Health),
		suspicions:  make(map[string]*Suspicion),
		probes:      make(map[uint64]*probeCycle),
		relays:      make(map[uint64]*relayState),
		nextProbeAt: now,
	}
	engine.queue.SetClusterSize(1)
	return engine, nil
}

// SetTransport installs the message carrier.
func (e *Engine) SetTransport(transport Transport) {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.transport = transport
}

// ID returns the engine's self ID.
func (e *Engine) ID() string { return e.cfg.SelfID }

// Run drives Step until ctx is cancelled. It is intended for real transports;
// deterministic simulations call Step directly.
func (e *Engine) Run(ctx context.Context) error {
	ticker := time.NewTicker(e.cfg.TickInterval)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-ticker.C:
			e.Step(e.clock.Now())
		}
	}
}

// Enqueue accepts a decoded inbound message using the clock's current time as
// arrival time.
func (e *Engine) Enqueue(msg *Message) {
	e.EnqueueAt(msg, e.clock.Now())
}

// EnqueueAt accepts a message that arrived at at. The simulator uses the
// scheduled delivery time so processing latency during a stall is observable.
func (e *Engine) EnqueueAt(msg *Message, at time.Time) {
	if msg == nil {
		return
	}
	if at.IsZero() {
		at = e.clock.Now()
	}
	e.mu.Lock()
	e.inbox = append(e.inbox, inboundEnvelope{msg: msg, arrivedAt: at})
	e.mu.Unlock()
}

// AddPeer adds a known peer with initial Alive/incarnation-zero record.
func (e *Engine) AddPeer(id string) {
	e.AddMember(Member{ID: id, State: StateAlive})
}

// AddMember inserts or updates a locally configured member. It never downgrades
// a newer gossip-derived state; address metadata is refreshed.
func (e *Engine) AddMember(member Member) {
	if member.ID == "" {
		return
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	now := e.clock.Now()
	if member.ID == e.cfg.SelfID {
		if member.Addr != "" {
			e.self.Addr = member.Addr
		}
		return
	}
	current, ok := e.members[member.ID]
	if !ok {
		if member.State == StateUnknown {
			member.State = StateAlive
		}
		member.LastContact = now
		copied := member
		e.members[member.ID] = &copied
	} else {
		if member.Addr != "" {
			current.Addr = member.Addr
		}
		if member.LastContact.IsZero() {
			current.LastContact = now
		}
	}
	e.queue.SetClusterSize(len(e.members))
}

// AnnounceLeave marks the local node as voluntarily Left and enqueues the
// state rumor. The caller should stop Run/close transport after the rumor has
// had an opportunity to piggyback.
func (e *Engine) AnnounceLeave(now time.Time) Update {
	e.mu.Lock()
	defer e.mu.Unlock()
	if now.IsZero() {
		now = e.clock.Now()
	}
	e.self.State = StateLeft
	e.self.LastContact = now
	leave := Update{
		ID:          e.cfg.SelfID,
		Incarnation: e.self.Incarnation,
		State:       StateLeft,
		Reporter:    e.cfg.SelfID,
	}
	e.queue.Add(leave)
	e.nextProbeAt = now
	e.emitLocked(Event{
		Type:        EventMemberChanged,
		Time:        now,
		NodeID:      e.cfg.SelfID,
		State:       StateLeft,
		Incarnation: e.self.Incarnation,
		Reporter:    e.cfg.SelfID,
		Detail:      "voluntary leave",
	})
	return leave
}

// Rejoin increments the local incarnation and announces Alive. It is the
// explicit control-plane path for a node returning after a long partition or
// graceful leave whose same-incarnation terminal state may have spread.
func (e *Engine) Rejoin(now time.Time) Update {
	e.mu.Lock()
	defer e.mu.Unlock()
	if now.IsZero() {
		now = e.clock.Now()
	}
	e.self.Incarnation++
	e.self.State = StateAlive
	e.self.LastContact = now
	alive := Update{
		ID:          e.cfg.SelfID,
		Incarnation: e.self.Incarnation,
		State:       StateAlive,
		Reporter:    e.cfg.SelfID,
	}
	e.queue.Add(alive)
	e.nextProbeAt = now
	e.emitLocked(Event{
		Type:        EventSelfRefuted,
		Time:        now,
		NodeID:      e.cfg.SelfID,
		State:       StateAlive,
		Incarnation: e.self.Incarnation,
		Reporter:    e.cfg.SelfID,
		Detail:      "explicit rejoin with higher incarnation",
	})
	return alive
}

// Snapshot returns all membership records sorted by ID.
func (e *Engine) Snapshot() []Member {
	e.mu.Lock()
	defer e.mu.Unlock()
	ids := sortedIDs(e.members)
	out := make([]Member, 0, len(ids))
	for _, id := range ids {
		out = append(out, *e.members[id])
	}
	return out
}

// MemberByID returns a copy of one membership record.
func (e *Engine) MemberByID(id string) (Member, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	member, ok := e.members[id]
	if !ok {
		return Member{}, false
	}
	return *member, true
}

// Health returns the current LHA score and stretching multiplier.
func (e *Engine) Health() (score, multiplier float64) {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.health.Score(), e.health.Multiplier()
}

// Stats returns a copy of counters and current queue/health state.
func (e *Engine) Stats() Stats {
	e.mu.Lock()
	defer e.mu.Unlock()
	timeouts, refutations, lateProbes, successes := e.health.Counters()
	stats := e.stats
	stats.HealthScore = e.health.Score()
	stats.HealthMultiplier = e.health.Multiplier()
	stats.QueueDepth = e.queue.Len()
	stats.HealthTimeouts = timeouts
	stats.HealthRefutations = refutations
	stats.LateProbes = lateProbes
	stats.ProbeSuccesses = successes
	return stats
}

// SuspicionInfo returns the dogpile state for a target, if present.
func (e *Engine) SuspicionInfo(target string) (deadline time.Time, timeout time.Duration, confirmers []string, ok bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	suspicion, exists := e.suspicions[target]
	if !exists {
		return time.Time{}, 0, nil, false
	}
	confirmers = make([]string, 0, len(suspicion.Confirmers))
	for reporter := range suspicion.Confirmers {
		confirmers = append(confirmers, reporter)
	}
	sort.Strings(confirmers)
	return suspicion.Deadline, suspicion.Timeout, confirmers, true
}

// PendingGossip returns a copy of the coalesced broadcast queue.
func (e *Engine) PendingGossip() []Update {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.queue.Pending()
}

// Step advances one deterministic observation tick at now. It drains inbox,
// advances suspicion/probe timers and starts the next due probe round.
func (e *Engine) Step(now time.Time) []Event {
	if now.IsZero() {
		now = e.clock.Now()
	}
	e.mu.Lock()
	events := e.stepLocked(now)
	e.mu.Unlock()
	if e.cfg.OnEvent != nil {
		for _, event := range events {
			e.cfg.OnEvent(event)
		}
	}
	return events
}

func (e *Engine) stepLocked(now time.Time) []Event {
	e.eventBuffer = e.eventBuffer[:0]
	e.queue.SetClusterSize(len(e.members))

	inbox := e.inbox
	e.inbox = nil
	for _, envelope := range inbox {
		e.handleMessageLocked(envelope.msg, envelope.arrivedAt, now)
	}

	e.processSuspicionsLocked(now)
	e.processProbesLocked(now)
	e.processRelaysLocked(now)
	e.maybeStartProbeLocked(now)

	events := e.eventBuffer
	return events
}

func (e *Engine) emitLocked(event Event) {
	if event.Time.IsZero() {
		event.Time = e.clock.Now()
	}
	e.eventBuffer = append(e.eventBuffer, event)
}

func (e *Engine) handleMessageLocked(msg *Message, arrivedAt, now time.Time) {
	if msg == nil {
		return
	}
	e.stats.MessagesReceived++
	if arrivedAt.IsZero() {
		arrivedAt = now
	}

	e.observeSenderLocked(msg, now)
	for _, update := range msg.Updates {
		e.applyUpdateLocked(update, now, msg.From)
	}

	switch msg.Type {
	case MessagePing:
		e.handlePingLocked(msg, arrivedAt, now)
	case MessageAck:
		e.handleAckLocked(msg, now)
	case MessagePingReq:
		e.handlePingReqLocked(msg, now)
	case MessageRelayAck:
		e.handleRelayAckLocked(msg, now)
	case MessageGossip:
		// Updates were already merged above.
	}
}

func (e *Engine) observeSenderLocked(msg *Message, now time.Time) {
	if msg.From == "" || msg.From == e.cfg.SelfID {
		return
	}
	member, ok := e.members[msg.From]
	if !ok {
		member = &Member{ID: msg.From, State: StateAlive}
		e.members[msg.From] = member
	}
	member.LastContact = now
	if msg.SenderIncarnation > member.Incarnation {
		update := Update{
			ID:          msg.From,
			Incarnation: msg.SenderIncarnation,
			State:       StateAlive,
			Reporter:    msg.From,
		}
		e.mergeRemoteUpdateLocked(update, now)
	}
}

func (e *Engine) applyUpdateLocked(update Update, now time.Time, fallbackReporter string) {
	if update.ID == "" || !update.State.Valid() {
		return
	}
	if update.ID == e.cfg.SelfID {
		e.handleSelfSuspectLocked(update, now)
		return
	}
	e.mergeRemoteUpdateLocked(update, now)
	e.observeSuspectConfirmationLocked(update, now, fallbackReporter)
}

func (e *Engine) mergeRemoteUpdateLocked(update Update, now time.Time) {
	member, ok := e.members[update.ID]
	if !ok {
		member = &Member{ID: update.ID}
		e.members[update.ID] = member
	}
	merged, changed := MergeMember(*member, update)
	if !changed {
		return
	}
	*member = merged
	member.LastContact = now
	e.queue.Add(update)
	e.emitLocked(Event{
		Type:        EventMemberChanged,
		Time:        now,
		NodeID:      update.ID,
		State:       update.State,
		Incarnation: update.Incarnation,
		Reporter:    update.Reporter,
	})
	if update.State == StateDead || update.State == StateLeft ||
		(update.State == StateAlive && update.Incarnation > member.Incarnation) {
		delete(e.suspicions, update.ID)
	}
}

func (e *Engine) handleSelfSuspectLocked(update Update, now time.Time) {
	if update.State != StateSuspect {
		return
	}
	if update.Incarnation < e.self.Incarnation {
		return
	}
	newIncarnation := e.self.Incarnation + 1
	if update.Incarnation+1 > newIncarnation {
		newIncarnation = update.Incarnation + 1
	}
	e.self.Incarnation = newIncarnation
	e.self.State = StateAlive
	e.self.LastContact = now

	refutation := Update{
		ID:          e.cfg.SelfID,
		Incarnation: newIncarnation,
		State:       StateAlive,
		Reporter:    e.cfg.SelfID,
	}
	e.queue.Add(refutation)
	e.health.RecordSelfRefutation()
	e.stats.SelfRefutations++

	// React immediately in this Step: the normal probe scheduler runs after
	// inbox draining and will carry the new Alive rumor in the next Ping.
	e.nextProbeAt = now

	score, multiplier := e.health.Score(), e.health.Multiplier()
	e.emitLocked(Event{
		Type:        EventSelfRefuted,
		Time:        now,
		NodeID:      e.cfg.SelfID,
		State:       StateAlive,
		Incarnation: newIncarnation,
		Reporter:    update.Reporter,
		HealthScore: score,
		Multiplier:  multiplier,
		Detail:      "higher incarnation Alive refutation",
	})
}

func (e *Engine) observeSuspectConfirmationLocked(update Update, now time.Time, fallbackReporter string) {
	if update.State != StateSuspect || update.ID == e.cfg.SelfID {
		return
	}
	member := e.members[update.ID]
	if member == nil || member.State != StateSuspect || update.Incarnation < member.Incarnation {
		return
	}

	suspicion := e.suspicions[update.ID]
	if suspicion == nil || suspicion.Incarnation != update.Incarnation {
		suspicion = &Suspicion{
			Target:      update.ID,
			Incarnation: update.Incarnation,
			StartedAt:   now,
			Confirmers:  make(map[string]struct{}),
		}
		e.suspicions[update.ID] = suspicion
	}

	reporter := update.Reporter
	if reporter == "" {
		reporter = fallbackReporter
	}
	// A rumor originally created by this node is an echo of local evidence, not
	// an independent dogpile confirmation.
	isNewConfirmer := false
	if reporter != "" && reporter != e.cfg.SelfID {
		if _, exists := suspicion.Confirmers[reporter]; !exists {
			suspicion.Confirmers[reporter] = struct{}{}
			isNewConfirmer = true
		}
	}

	timeout := e.cfg.Dogpile.Timeout(len(suspicion.Confirmers))
	suspicion.Timeout = timeout
	if isNewConfirmer || suspicion.Deadline.IsZero() {
		suspicion.Deadline = now.Add(timeout)
		score, multiplier := e.health.Score(), e.health.Multiplier()
		e.emitLocked(Event{
			Type:        EventSuspectConfirmed,
			Time:        now,
			NodeID:      update.ID,
			State:       StateSuspect,
			Incarnation: update.Incarnation,
			Reporter:    reporter,
			Confirmers:  len(suspicion.Confirmers),
			Timeout:     timeout,
			HealthScore: score,
			Multiplier:  multiplier,
			Detail:      "logarithmic dogpile timeout recomputed",
		})
	}
}

func (e *Engine) processSuspicionsLocked(now time.Time) {
	ids := make([]string, 0, len(e.suspicions))
	for id := range e.suspicions {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	for _, id := range ids {
		suspicion := e.suspicions[id]
		if now.Before(suspicion.Deadline) {
			continue
		}
		member := e.members[id]
		if member == nil || member.State != StateSuspect || member.Incarnation != suspicion.Incarnation {
			delete(e.suspicions, id)
			continue
		}
		member.State = StateDead
		member.LastContact = now
		dead := Update{
			ID:          id,
			Incarnation: member.Incarnation,
			State:       StateDead,
			Reporter:    e.cfg.SelfID,
		}
		e.queue.Add(dead)
		delete(e.suspicions, id)
		e.stats.DeadDeclared++
		e.emitLocked(Event{
			Type:        EventDeadDeclared,
			Time:        now,
			NodeID:      id,
			State:       StateDead,
			Incarnation: member.Incarnation,
			Reporter:    e.cfg.SelfID,
			Detail:      "suspect timeout expired",
		})
	}
}

func (e *Engine) maybeStartProbeLocked(now time.Time) {
	if now.Before(e.nextProbeAt) {
		return
	}
	target := e.selectProbeTargetLocked()
	if target == "" {
		e.nextProbeAt = now.Add(e.cfg.ProbeInterval)
		return
	}

	e.nextSeq++
	seq := e.nextSeq
	cycle := &probeCycle{
		Seq:           seq,
		Target:        target,
		StartedAt:     now,
		DirectTimeout: e.effectiveProbeTimeout(),
	}
	e.probes[seq] = cycle

	ping := &Message{Type: MessagePing, From: e.cfg.SelfID, To: target, Seq: seq}
	if err := e.sendLocked(ping); err != nil {
		// The cycle remains active and its timeout path will make the same
		// failure decision as a lost ping.
		e.stats.SendErrors++
	}
	e.stats.ProbesStarted++
	e.nextProbeAt = now.Add(e.effectiveProbeInterval())
}

func (e *Engine) selectProbeTargetLocked() string {
	candidates := make([]string, 0, len(e.members))
	for id, member := range e.members {
		if id == e.cfg.SelfID {
			continue
		}
		if member.State == StateAlive || member.State == StateSuspect {
			candidates = append(candidates, id)
		}
	}
	if len(candidates) == 0 {
		return ""
	}
	sort.Strings(candidates)
	e.rng.Shuffle(len(candidates), func(i, j int) {
		candidates[i], candidates[j] = candidates[j], candidates[i]
	})
	return candidates[0]
}

func (e *Engine) selectHelpersLocked(target string, k int) []string {
	candidates := make([]string, 0, len(e.members))
	for id, member := range e.members {
		if id == e.cfg.SelfID || id == target {
			continue
		}
		if member.State == StateAlive || member.State == StateSuspect {
			candidates = append(candidates, id)
		}
	}
	sort.Strings(candidates)
	e.rng.Shuffle(len(candidates), func(i, j int) {
		candidates[i], candidates[j] = candidates[j], candidates[i]
	})
	if k > len(candidates) {
		k = len(candidates)
	}
	if k <= 0 {
		return nil
	}
	return candidates[:k]
}

func (e *Engine) processProbesLocked(now time.Time) {
	seqs := make([]uint64, 0, len(e.probes))
	for seq := range e.probes {
		seqs = append(seqs, seq)
	}
	sort.Slice(seqs, func(i, j int) bool { return seqs[i] < seqs[j] })

	for _, seq := range seqs {
		cycle := e.probes[seq]
		if cycle == nil {
			continue
		}

		if !cycle.DirectResolved {
			if now.Sub(cycle.StartedAt) < e.effectiveProbeTimeout() {
				continue
			}
			cycle.DirectResolved = true
			e.health.RecordProbeTimeout()
			e.stats.DirectTimeouts++
			e.emitLocked(Event{
				Type:   EventProbeTimeout,
				Time:   now,
				NodeID: cycle.Target,
				Detail: "direct Ping timeout",
			})

			helpers := e.selectHelpersLocked(cycle.Target, e.cfg.ProbeK)
			if len(helpers) == 0 {
				e.failProbeLocked(cycle.Target, now)
				delete(e.probes, seq)
				continue
			}
			cycle.Helpers = helpers
			cycle.IndirectSent = true
			cycle.IndirectStartedAt = now
			cycle.IndirectTimeout = e.effectiveIndirectTimeout()
			cycle.IndirectDeadline = now.Add(cycle.IndirectTimeout)

			for _, helper := range helpers {
				request := &Message{
					Type:   MessagePingReq,
					From:   e.cfg.SelfID,
					To:     helper,
					Seq:    cycle.Seq,
					Target: cycle.Target,
				}
				if err := e.sendLocked(request); err != nil {
					e.stats.SendErrors++
				}
			}
			continue
		}

		if cycle.IndirectSent && now.Sub(cycle.IndirectStartedAt) >= e.effectiveIndirectTimeout() {
			e.stats.IndirectTimeouts++
			if cycle.IndirectOK == 0 {
				e.failProbeLocked(cycle.Target, now)
			} else {
				e.health.RecordProbeSuccess()
			}
			delete(e.probes, seq)
		}
	}
}

func (e *Engine) failProbeLocked(target string, now time.Time) {
	member := e.members[target]
	if member == nil || member.State == StateDead || member.State == StateLeft {
		return
	}
	if member.State != StateSuspect {
		member.State = StateSuspect
		e.stats.SuspectDeclared++
		suspect := Update{
			ID:          target,
			Incarnation: member.Incarnation,
			State:       StateSuspect,
			Reporter:    e.cfg.SelfID,
		}
		e.queue.Add(suspect)
		e.emitLocked(Event{
			Type:        EventSuspectDeclared,
			Time:        now,
			NodeID:      target,
			State:       StateSuspect,
			Incarnation: member.Incarnation,
			Reporter:    e.cfg.SelfID,
			Detail:      "direct and all indirect probes failed",
		})
	}

	suspicion := e.suspicions[target]
	if suspicion == nil || suspicion.Incarnation != member.Incarnation {
		suspicion = &Suspicion{
			Target:      target,
			Incarnation: member.Incarnation,
			StartedAt:   now,
			Confirmers:  make(map[string]struct{}),
		}
		e.suspicions[target] = suspicion
	}
	suspicion.Incarnation = member.Incarnation
	timeout := e.cfg.Dogpile.Timeout(len(suspicion.Confirmers))
	suspicion.Timeout = timeout
	suspicion.Deadline = now.Add(timeout)
}

func (e *Engine) handlePingLocked(msg *Message, arrivedAt, now time.Time) {
	if delay := now.Sub(arrivedAt); delay > e.cfg.Health.LateProbeThreshold {
		e.health.RecordLateProbe()
		e.stats.LateProbes++
		score, multiplier := e.health.Score(), e.health.Multiplier()
		e.emitLocked(Event{
			Type:        EventHealthChanged,
			Time:        now,
			NodeID:      msg.From,
			HealthScore: score,
			Multiplier:  multiplier,
			Timeout:     delay,
			Detail:      "inbound Probe processed late",
		})
	}

	ack := &Message{
		Type: MessageAck,
		From: e.cfg.SelfID,
		To:   msg.From,
		Seq:  msg.Seq,
	}
	if err := e.sendLocked(ack); err != nil {
		e.stats.SendErrors++
	}
}

func (e *Engine) handleAckLocked(msg *Message, now time.Time) {
	e.stats.AcksReceived++
	if relay := e.relays[msg.Seq]; relay != nil && relay.Target == msg.From {
		delete(e.relays, msg.Seq)
		relayAck := &Message{
			Type:   MessageRelayAck,
			From:   e.cfg.SelfID,
			To:     relay.Origin,
			Seq:    relay.OriginSeq,
			Target: relay.Target,
			OK:     true,
		}
		if err := e.sendLocked(relayAck); err != nil {
			e.stats.SendErrors++
		}
		return
	}
	cycle := e.probes[msg.Seq]
	if cycle == nil || cycle.Target != msg.From {
		return
	}
	e.health.RecordProbeSuccess()
	delete(e.probes, msg.Seq)
}

func (e *Engine) handlePingReqLocked(msg *Message, now time.Time) {
	e.stats.PingReqsReceived++
	if msg.Target == "" || msg.From == "" {
		return
	}
	e.nextRelaySeq++
	relaySeq := e.nextRelaySeq
	e.relays[relaySeq] = &relayState{
		Seq:       relaySeq,
		Origin:    msg.From,
		OriginSeq: msg.Seq,
		Target:    msg.Target,
		StartedAt: now,
		Deadline:  now.Add(e.effectiveIndirectTimeout()),
	}

	ping := &Message{
		Type:           MessagePing,
		From:           e.cfg.SelfID,
		To:             msg.Target,
		Seq:            relaySeq,
		RelayTo:        msg.From,
		RelayOriginSeq: msg.Seq,
	}
	if err := e.sendLocked(ping); err != nil {
		e.stats.SendErrors++
	}
}

func (e *Engine) handleRelayAckLocked(msg *Message, now time.Time) {
	e.stats.RelayAcksReceived++
	if !msg.OK {
		return
	}
	cycle := e.probes[msg.Seq]
	if cycle == nil || cycle.Target != msg.Target || !cycle.IndirectSent {
		return
	}
	cycle.IndirectOK++
	e.health.RecordProbeSuccess()
	delete(e.probes, msg.Seq)
}

func (e *Engine) processRelaysLocked(now time.Time) {
	seqs := make([]uint64, 0, len(e.relays))
	for seq := range e.relays {
		seqs = append(seqs, seq)
	}
	sort.Slice(seqs, func(i, j int) bool { return seqs[i] < seqs[j] })
	for _, seq := range seqs {
		relay := e.relays[seq]
		if now.Before(relay.Deadline) {
			continue
		}
		delete(e.relays, seq)
		failure := &Message{
			Type:   MessageRelayAck,
			From:   e.cfg.SelfID,
			To:     relay.Origin,
			Seq:    relay.OriginSeq,
			Target: relay.Target,
			OK:     false,
		}
		if err := e.sendLocked(failure); err != nil {
			e.stats.SendErrors++
		}
	}
}

func (e *Engine) sendLocked(msg *Message) error {
	if msg == nil {
		return nil
	}
	if msg.From == "" {
		msg.From = e.cfg.SelfID
	}
	msg.SenderIncarnation = e.self.Incarnation
	if len(msg.Updates) == 0 {
		var buddy *Update
		if member, ok := e.members[msg.To]; ok && member.State == StateSuspect {
			buddyUpdate := Update{
				ID:          member.ID,
				Incarnation: member.Incarnation,
				State:       StateSuspect,
				Reporter:    e.cfg.SelfID,
			}
			buddy = &buddyUpdate
		}
		if buddy == nil {
			msg.Updates = e.queue.TakeBatch(msg.To, e.cfg.PiggybackBatch)
		} else {
			msg.Updates = e.queue.TakeBatch(msg.To, e.cfg.PiggybackBatch, *buddy)
		}
	}
	e.stats.MessagesSent++
	if e.transport == nil {
		e.stats.SendErrors++
		return ErrNoTransport
	}
	if err := e.transport.Send(msg); err != nil {
		e.stats.SendErrors++
		return err
	}
	return nil
}

func (e *Engine) effectiveProbeInterval() time.Duration {
	return scaleDuration(e.cfg.ProbeInterval, e.health.Multiplier())
}

func (e *Engine) effectiveProbeTimeout() time.Duration {
	return scaleDuration(e.cfg.ProbeTimeout, e.health.Multiplier())
}

func (e *Engine) effectiveIndirectTimeout() time.Duration {
	return scaleDuration(e.cfg.IndirectTimeout, e.health.Multiplier())
}

func scaleDuration(base time.Duration, multiplier float64) time.Duration {
	if multiplier <= 1 {
		return base
	}
	return time.Duration(float64(base) * multiplier)
}
