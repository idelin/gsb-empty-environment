package ikechild

import (
	"errors"
	"fmt"
	"sort"
	"sync"
)

type attemptState uint8

const (
	attemptSent attemptState = iota
	attemptWinner
	attemptLoser
	attemptDone
)

// rekeyAttempt tracks one CREATE_CHILD_SA exchange initiated by this
// coordinator.
type rekeyAttempt struct {
	exchangeID  uint64
	nonce       []byte
	oldSAID     uint64
	candidateID uint64
	newLocalSPI SPI
	state       attemptState
}

// rekeySession bundles the two crossing REKEY_SA attempts for one old Child SA
// lineage and records the deterministic arbitration outcome.
type rekeySession struct {
	id              uint64
	oldSAID         uint64
	localExchangeID uint64
	peerExchangeID  uint64
	localNonce      []byte
	peerNonce       []byte
	decided         bool
	decision        Side
}

type pendingDelete struct {
	saID uint64
	spis []SPI
}

// ArbitrationView is a value snapshot of a resolved simultaneous-rekey session.
type ArbitrationView struct {
	SessionID       uint64
	OldSAID         uint64
	LocalExchangeID uint64
	PeerExchangeID  uint64
	LocalNonce      []byte
	PeerNonce       []byte
	Decided         bool
	Decision        Side
}

// Coordinator is the importable IKEv2 Child SA coordination engine. It owns
// the bidirectional SPI maps, the SA lifecycle state machine and the
// simultaneous-rekey arbitration. All exported methods are safe for concurrent
// use; the returned Message values are independent of internal state.
type Coordinator struct {
	mu sync.Mutex

	cfg Config

	nextSAID       uint64
	nextExchangeID uint64
	nextSessionID  uint64

	saByID        map[uint64]*ChildSA
	byLocalSPI    map[SPI]*ChildSA
	byRemoteSPI   map[SPI]*ChildSA
	spiHistory    map[SPI]uint64
	attempts      map[uint64]*rekeyAttempt
	sessions      map[uint64]*rekeySession
	sessionByOld  map[uint64]uint64
	tombstones    map[SPI]struct{}
	pendingDelete map[uint64]*pendingDelete

	activeID uint64
	events   []Event
}

// NewCoordinator creates a Coordinator with the given configuration. A zero
// Config is replaced by DefaultConfig values.
func NewCoordinator(cfg Config) *Coordinator {
	if cfg.WindowSize <= 0 {
		cfg.WindowSize = DefaultESNWindow
	}
	if cfg.AllocateSPI == nil {
		cfg.AllocateSPI = NewSPICounter(0x00001000).Next
	}
	if cfg.GenerateNonce == nil {
		cfg.GenerateNonce = RandomNonce
	}
	return &Coordinator{
		cfg:           cfg,
		saByID:        make(map[uint64]*ChildSA),
		byLocalSPI:    make(map[SPI]*ChildSA),
		byRemoteSPI:   make(map[SPI]*ChildSA),
		spiHistory:    make(map[SPI]uint64),
		attempts:      make(map[uint64]*rekeyAttempt),
		sessions:      make(map[uint64]*rekeySession),
		sessionByOld:  make(map[uint64]uint64),
		tombstones:    make(map[SPI]struct{}),
		pendingDelete: make(map[uint64]*pendingDelete),
	}
}

// InstallChild installs the bootstrap Child SA (for example the pair negotiated
// by IKE_AUTH). localSPI is this endpoint's inbound SPI; remoteSPI is the
// peer's inbound SPI used for outbound packets. The selectors describe the
// local and remote traffic sides respectively.
func (c *Coordinator) InstallChild(localSPI, remoteSPI SPI, localTS, remoteTS []TrafficSelector) (SAView, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	if localSPI == 0 {
		return SAView{}, fmt.Errorf("%w: local SPI must be nonzero", ErrInvalidMessage)
	}
	if c.spiBoundLocked(localSPI) {
		return SAView{}, fmt.Errorf("%w: local SPI %s", ErrDuplicateSPI, localSPI)
	}
	if remoteSPI != 0 && c.spiBoundLocked(remoteSPI) {
		return SAView{}, fmt.Errorf("%w: remote SPI %s", ErrDuplicateSPI, remoteSPI)
	}

	sa := c.newSALocked()
	sa.state = StateActive
	sa.role = RoleUnspecified
	sa.localSPI = localSPI
	sa.remoteSPI = remoteSPI
	sa.localTS = cloneTSList(localTS)
	sa.remoteTS = cloneTSList(remoteTS)
	sa.inbound = NewESNWindow(c.cfg.WindowSize)
	sa.outSeq = NewSeqCounter(1)

	c.byLocalSPI[localSPI] = sa
	if remoteSPI != 0 {
		c.byRemoteSPI[remoteSPI] = sa
	}
	c.spiHistory[localSPI] = sa.id
	if remoteSPI != 0 {
		c.spiHistory[remoteSPI] = sa.id
	}
	c.activeID = sa.id
	c.logLocked(EventInstalled, "bootstrap Child SA installed", sa.id, 0, localSPI, 0)
	return sa.viewLocked(), nil
}

// InitiateRekey starts a Child SA rekey (the daemon sends a CREATE_CHILD_SA
// request with a REKEY_SA notify). It reserves the new local SPI and the
// winner/loser candidate SA and returns the wire message to send.
func (c *Coordinator) InitiateRekey(req RekeyRequest) (*Message, SAView, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	old := c.resolveSPILocked(req.OldSPI)
	if old == nil {
		return nil, SAView{}, fmt.Errorf("%w: rekey target SPI %s", ErrUnknownSPI, req.OldSPI)
	}
	newSPI := req.NewLocalSPI
	if newSPI == 0 {
		newSPI = c.allocateSPILocked()
	}
	if c.spiBoundLocked(newSPI) {
		return nil, SAView{}, fmt.Errorf("%w: new local SPI %s", ErrDuplicateSPI, newSPI)
	}
	nonce := cloneBytes(req.Nonce)
	if len(nonce) == 0 {
		nonce = c.cfg.GenerateNonce()
	}
	if len(nonce) == 0 {
		return nil, SAView{}, errors.New("ikechild: rekey nonce must not be empty")
	}

	exchangeID := c.nextExchangeIDLocked()
	sa := c.newSALocked()
	sa.role = RoleInitiator
	sa.exchangeID = exchangeID
	sa.localSPI = newSPI
	sa.nonce = cloneBytes(nonce)
	sa.state = StateCandidate
	sa.localTS = cloneTSList(req.TSi)
	sa.remoteTS = cloneTSList(req.TSr)
	sa.inbound = NewESNWindow(c.cfg.WindowSize)
	sa.outSeq = NewSeqCounter(1)
	c.byLocalSPI[newSPI] = sa
	c.spiHistory[newSPI] = sa.id

	c.attempts[exchangeID] = &rekeyAttempt{
		exchangeID:  exchangeID,
		nonce:       cloneBytes(nonce),
		oldSAID:     old.id,
		candidateID: sa.id,
		newLocalSPI: newSPI,
		state:       attemptSent,
	}

	sessionID := c.nextSessionIDLocked()
	c.sessions[sessionID] = &rekeySession{
		id:              sessionID,
		oldSAID:         old.id,
		localExchangeID: exchangeID,
		localNonce:      cloneBytes(nonce),
	}
	c.sessionByOld[old.id] = sessionID

	msg := &Message{
		Kind:         MessageCreateRequest,
		ExchangeID:   exchangeID,
		Ni:           cloneBytes(nonce),
		InitiatorSPI: newSPI,
		TSi:          cloneTSList(req.TSi),
		TSr:          cloneTSList(req.TSr),
		RekeySPI:     old.localSPI,
	}
	c.logLocked(EventRekeyStarted, fmt.Sprintf("rekey exchange %d nonce=%x", exchangeID, nonce), sa.id, exchangeID, newSPI, 0)
	return msg, sa.viewLocked(), nil
}

// BeginHalfClose starts an orderly local teardown of one SA: outbound
// sequencing stops immediately, the inbound ESN window keeps draining, and a
// DELETE message is returned. The SA is removed from the SPI maps when the
// peer's DELETE is processed or the INFORMATIONAL ACK for our DELETE arrives.
func (c *Coordinator) BeginHalfClose(saID uint64) (*Message, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	sa := c.saByID[saID]
	if sa == nil {
		return nil, ErrSANotFound
	}
	if sa.state == StateDeleted {
		return nil, fmt.Errorf("%w: SA %d already deleted", ErrSANotFound, saID)
	}
	sa.outboundClosed = true
	sa.state = StateDeletePending

	actions := make([]*Message, 0, 1)
	c.emitDeleteLocked(sa, &actions)
	return actions[0], nil
}

// Handle processes one inbound abstract IKEv2 message and returns the messages
// the daemon must transmit in response (CREATE responses, DELETEs and ACKs).
// It never performs I/O itself; the caller owns transport and delivery order.
func (c *Coordinator) Handle(msg *Message) ([]*Message, error) {
	if msg == nil {
		return nil, ErrInvalidMessage
	}
	c.mu.Lock()
	defer c.mu.Unlock()

	switch msg.Kind {
	case MessageCreateRequest:
		return c.handleCreateRequestLocked(msg)
	case MessageCreateResponse:
		return c.handleCreateResponseLocked(msg)
	case MessageDelete:
		return c.handleDeleteLocked(msg)
	case MessageInformationalAck:
		return c.handleAckLocked(msg)
	default:
		return nil, fmt.Errorf("%w: unknown kind %d", ErrInvalidMessage, msg.Kind)
	}
}

// InboundSequence feeds a wire 32-bit ESN value for the SA keyed by the
// local (inbound) SPI. It returns the inferred full sequence number and the
// replay verdict. ErrUnknownSPI means no SA (including a tombstoned/unmapped
// one) owns the SPI; duplicate and stale sequences are reported via Verdict.
func (c *Coordinator) InboundSequence(spi SPI, wireLow uint32) (InboundResult, error) {
	c.mu.Lock()
	sa := c.byLocalSPI[spi]
	var state SAState
	if sa != nil {
		state = sa.state
	}
	window := (*ESNWindow)(nil)
	if sa != nil {
		window = sa.inbound
	}
	c.mu.Unlock()

	if sa == nil || window == nil {
		return InboundResult{}, fmt.Errorf("%w: inbound SPI %s", ErrUnknownSPI, spi)
	}
	full, verdict := window.Check(wireLow)
	return InboundResult{FullSeq: full, Verdict: verdict, State: state}, nil
}

// NextOutbound consumes the next outbound sequence number for the SA whose
// peer inbound SPI is spi (the SPI stamped on outgoing packets). It returns
// the full 64-bit sequence and the low 32 bits for the wire.
func (c *Coordinator) NextOutbound(spi SPI) (full uint64, wireLow uint32, err error) {
	c.mu.Lock()
	sa := c.byRemoteSPI[spi]
	var counter *SeqCounter
	closed := false
	var state SAState
	if sa != nil {
		counter = sa.outSeq
		closed = sa.outboundClosed
		state = sa.state
	}
	c.mu.Unlock()

	if sa == nil || counter == nil {
		return 0, 0, fmt.Errorf("%w: outbound SPI %s", ErrUnknownSPI, spi)
	}
	if closed || state != StateActive {
		return 0, 0, ErrOutboundClosed
	}
	full, wireLow = counter.Next()
	return full, wireLow, nil
}

// ListSAs returns value snapshots of every SA record in id order, including
// deleted history.
func (c *Coordinator) ListSAs() []SAView {
	c.mu.Lock()
	defer c.mu.Unlock()
	ids := make([]uint64, 0, len(c.saByID))
	for id := range c.saByID {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	views := make([]SAView, 0, len(ids))
	for _, id := range ids {
		views = append(views, c.saByID[id].viewLocked())
	}
	return views
}

// GetSA returns a snapshot of one SA.
func (c *Coordinator) GetSA(id uint64) (SAView, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	sa := c.saByID[id]
	if sa == nil {
		return SAView{}, false
	}
	return sa.viewLocked(), true
}

// LookupSPI resolves an SPI in either direction of the bidirectional map.
func (c *Coordinator) LookupSPI(spi SPI) (SAView, Direction, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if sa := c.byLocalSPI[spi]; sa != nil {
		return sa.viewLocked(), DirectionInbound, true
	}
	if sa := c.byRemoteSPI[spi]; sa != nil {
		return sa.viewLocked(), DirectionOutbound, true
	}
	return SAView{}, 0, false
}

// ActiveSA returns the snapshot of the SA currently preferred as the
// traffic-carrying winner (the most recently activated winner).
func (c *Coordinator) ActiveSA() (SAView, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	sa := c.saByID[c.activeID]
	if sa == nil {
		return SAView{}, false
	}
	return sa.viewLocked(), true
}

// Arbitrations returns snapshots of all rekey sessions, oldest first.
func (c *Coordinator) Arbitrations() []ArbitrationView {
	c.mu.Lock()
	defer c.mu.Unlock()
	ids := make([]uint64, 0, len(c.sessions))
	for id := range c.sessions {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	out := make([]ArbitrationView, 0, len(ids))
	for _, id := range ids {
		s := c.sessions[id]
		out = append(out, ArbitrationView{
			SessionID:       s.id,
			OldSAID:         s.oldSAID,
			LocalExchangeID: s.localExchangeID,
			PeerExchangeID:  s.peerExchangeID,
			LocalNonce:      cloneBytes(s.localNonce),
			PeerNonce:       cloneBytes(s.peerNonce),
			Decided:         s.decided,
			Decision:        s.decision,
		})
	}
	return out
}

// Events returns a copy of the audit trail (empty unless Config.EnableEventLog).
func (c *Coordinator) Events() []Event {
	c.mu.Lock()
	defer c.mu.Unlock()
	return append([]Event(nil), c.events...)
}

// ---------------------------------------------------------------------------
// Internal state machine (all methods assume c.mu is held).
// ---------------------------------------------------------------------------

func (c *Coordinator) handleCreateRequestLocked(m *Message) ([]*Message, error) {
	if m == nil || m.Kind != MessageCreateRequest {
		return nil, fmt.Errorf("%w: expected CREATE_CHILD_SA request", ErrInvalidMessage)
	}
	old := c.resolveControlSPILocked(m.RekeySPI)
	if old == nil {
		return nil, fmt.Errorf("%w: REKEY_SA SPI %s", ErrUnknownSPI, m.RekeySPI)
	}
	if m.InitiatorSPI == 0 {
		return nil, fmt.Errorf("%w: request carries no initiator SPI", ErrInvalidMessage)
	}

	responderSPI := c.allocateSPILocked()

	// TSi is the initiator-side selector set; against our maps that is the
	// old SA's RemoteTS. TSr is the responder side = our LocalTS.
	agreedTSi := NarrowSelectors(m.TSi, old.remoteTS)
	agreedTSr := NarrowSelectors(m.TSr, old.localTS)
	if len(agreedTSi) == 0 || len(agreedTSr) == 0 {
		return nil, fmt.Errorf("%w: traffic selector narrowing produced an empty set", ErrInvalidMessage)
	}

	cand := c.newSALocked()
	cand.role = RoleResponder
	cand.exchangeID = m.ExchangeID
	cand.nonce = cloneBytes(m.Ni)
	cand.localSPI = responderSPI
	cand.remoteSPI = m.InitiatorSPI
	cand.localTS = agreedTSr
	cand.remoteTS = agreedTSi
	cand.state = StateCandidate
	cand.inbound = NewESNWindow(c.cfg.WindowSize)
	cand.outSeq = NewSeqCounter(1)

	if c.spiBoundLocked(responderSPI) {
		return nil, fmt.Errorf("%w: responder SPI %s", ErrDuplicateSPI, responderSPI)
	}
	if existing := c.byRemoteSPI[m.InitiatorSPI]; existing != nil && existing != cand {
		return nil, fmt.Errorf("%w: initiator SPI %s", ErrDuplicateSPI, m.InitiatorSPI)
	}
	c.byLocalSPI[responderSPI] = cand
	c.byRemoteSPI[m.InitiatorSPI] = cand
	c.spiHistory[responderSPI] = cand.id
	c.spiHistory[m.InitiatorSPI] = cand.id

	tombstone := c.tombstoneHitLocked(cand)
	if tombstone {
		cand.state = StateDeletePending
		c.logLocked(EventTombstoneHit, "new candidate SPI matches a prior DELETE tombstone", cand.id, m.ExchangeID, responderSPI, 0)
	}
	c.logLocked(EventCreateRequest,
		fmt.Sprintf("create request exch=%d ni=%x initiatorSPI=%s", m.ExchangeID, m.Ni, m.InitiatorSPI),
		cand.id, m.ExchangeID, responderSPI, 0)

	resp := &Message{
		Kind:         MessageCreateResponse,
		ExchangeID:   m.ExchangeID,
		Ni:           cloneBytes(m.Ni),
		Nr:           c.cfg.GenerateNonce(),
		InitiatorSPI: m.InitiatorSPI,
		ResponderSPI: responderSPI,
		TSi:          cloneTSList(agreedTSi),
		TSr:          cloneTSList(agreedTSr),
	}
	actions := []*Message{resp}

	sess := c.sessions[c.sessionByOld[old.id]]
	switch {
	case sess != nil && !sess.decided:
		att := c.attempts[sess.localExchangeID]
		if att != nil && len(sess.localNonce) > 0 {
			sess.peerExchangeID = m.ExchangeID
			sess.peerNonce = cloneBytes(m.Ni)
			decision, err := Arbitrate(sess.localNonce, m.Ni)
			if err != nil {
				return nil, err
			}
			sess.decided = true
			sess.decision = decision
			c.logLocked(EventCollision, "simultaneous REKEY_SA collision detected", old.id, m.ExchangeID, m.RekeySPI, decision)
			c.logLocked(EventArbitration,
				fmt.Sprintf("nonce arbitration winner=%s (local=%x peer=%x)", decision, sess.localNonce, m.Ni),
				old.id, m.ExchangeID, 0, decision)
			c.applyArbitrationLocked(sess, cand)
		} else if !tombstone {
			c.activateLocked(cand)
		}
	case sess != nil && sess.decided:
		// A delayed/duplicate crossing request for an already arbitrated
		// lineage: reconcile the freshly created candidate with the verdict.
		c.applyArbitrationLocked(sess, cand)
	default:
		if !tombstone {
			c.activateLocked(cand)
		}
	}

	c.reapLocked(&actions)
	return actions, nil
}

func (c *Coordinator) handleCreateResponseLocked(m *Message) ([]*Message, error) {
	if m == nil || m.Kind != MessageCreateResponse {
		return nil, fmt.Errorf("%w: expected CREATE_CHILD_SA response", ErrInvalidMessage)
	}
	att := c.attempts[m.ExchangeID]
	if att == nil {
		return nil, fmt.Errorf("%w: no local rekey exchange %d", ErrInvalidMessage, m.ExchangeID)
	}
	cand := c.saByID[att.candidateID]
	if cand == nil {
		return nil, fmt.Errorf("ikechild: candidate SA missing for exchange %d", m.ExchangeID)
	}
	c.logLocked(EventCreateResponse,
		fmt.Sprintf("create response exch=%d responderSPI=%s", m.ExchangeID, m.ResponderSPI),
		cand.id, m.ExchangeID, m.ResponderSPI, 0)

	// The response can arrive after the candidate was already removed by a
	// racing DELETE (loser cleanup). Never resurrect a deleted SA.
	if cand.state == StateDeleted {
		att.state = attemptDone
		c.logLocked(EventResponseAfterDelete, "response ignored: candidate already deleted", cand.id, m.ExchangeID, cand.localSPI, 0)
		return nil, nil
	}
	if m.ResponderSPI == 0 {
		return nil, fmt.Errorf("%w: response carries no responder SPI", ErrInvalidMessage)
	}
	if existing := c.byRemoteSPI[m.ResponderSPI]; existing != nil && existing != cand {
		return nil, fmt.Errorf("%w: responder SPI %s already bound", ErrDuplicateSPI, m.ResponderSPI)
	}

	cand.remoteSPI = m.ResponderSPI
	cand.localTS = cloneTSList(m.TSi)
	cand.remoteTS = cloneTSList(m.TSr)
	c.byRemoteSPI[m.ResponderSPI] = cand
	c.spiHistory[m.ResponderSPI] = cand.id

	actions := make([]*Message, 0, 2)
	sess := c.sessions[c.sessionByOld[att.oldSAID]]
	switch {
	case c.tombstoneHitLocked(cand):
		cand.state = StateDeletePending
		att.state = attemptLoser
		c.logLocked(EventTombstoneHit, "response SA matches DELETE tombstone", cand.id, m.ExchangeID, m.ResponderSPI, 0)
	case sess != nil && sess.decided:
		if sess.decision == SideLocal {
			att.state = attemptWinner
			cand.winner = true
			c.activateLocked(cand)
			c.retireOldLocked(att.oldSAID)
		} else {
			att.state = attemptLoser
			cand.winner = false
			cand.state = StateDeletePending
		}
	default:
		att.state = attemptDone
		cand.winner = true
		c.activateLocked(cand)
		c.retireOldLocked(att.oldSAID)
	}

	c.reapLocked(&actions)
	return actions, nil
}

func (c *Coordinator) handleDeleteLocked(m *Message) ([]*Message, error) {
	if m == nil || m.Kind != MessageDelete {
		return nil, fmt.Errorf("%w: expected DELETE", ErrInvalidMessage)
	}
	for _, spi := range m.DeleteSPIs {
		// A DELETE permanently retires this SPI; remembering it as a tombstone
		// lets a CREATE response/request that is still in flight be reaped
		// when it registers the same SPI later.
		c.tombstones[spi] = struct{}{}

		sa := c.resolveSPILocked(spi)
		if sa == nil {
			c.logLocked(EventDeleteUnknown,
				fmt.Sprintf("DELETE for unknown SPI %s recorded as tombstone", spi), 0, m.ExchangeID, spi, 0)
			continue
		}
		c.unbindLocked(sa)
		sa.state = StateDeleted
		sa.outboundClosed = true
		c.logLocked(EventDeleteReceived,
			fmt.Sprintf("DELETE removed SA %d (spi %s)", sa.id, spi), sa.id, m.ExchangeID, spi, 0)
	}

	ack := &Message{
		Kind:          MessageInformationalAck,
		ExchangeID:    c.nextExchangeIDLocked(),
		AckExchangeID: m.ExchangeID,
	}
	return []*Message{ack}, nil
}

func (c *Coordinator) handleAckLocked(m *Message) ([]*Message, error) {
	if m == nil || m.Kind != MessageInformationalAck {
		return nil, fmt.Errorf("%w: expected INFORMATIONAL ACK", ErrInvalidMessage)
	}
	c.logLocked(EventAckReceived, fmt.Sprintf("ack for delete exchange %d", m.AckExchangeID), 0, m.AckExchangeID, 0, 0)
	rec := c.pendingDelete[m.AckExchangeID]
	if rec == nil {
		// Duplicate or unsolicited ACK: idempotent no-op.
		return nil, nil
	}
	delete(c.pendingDelete, m.AckExchangeID)
	if sa := c.saByID[rec.saID]; sa != nil && sa.state != StateDeleted {
		c.unbindLocked(sa)
		sa.state = StateDeleted
		sa.outboundClosed = true
	}
	return nil, nil
}

// applyArbitrationLocked reconciles the two competing candidate SAs with the
// arbitration verdict. It is idempotent and safe to call when the winning
// exchange's response has already been processed (late arbitration): a
// prematurely activated local winner is demoted and reaped if the verdict
// says the peer won.
func (c *Coordinator) applyArbitrationLocked(sess *rekeySession, peerCand *ChildSA) {
	att := c.attempts[sess.localExchangeID]
	var localCand *ChildSA
	if att != nil {
		localCand = c.saByID[att.candidateID]
	}

	if sess.decision == SideLocal {
		// Our initiated exchange is the winner.
		if localCand != nil && localCand.state != StateDeleted {
			localCand.winner = true
			switch {
			case c.tombstoneHitLocked(localCand):
				localCand.state = StateDeletePending
			case localCand.remoteSPI != 0:
				// Its response already arrived: the winner pair is complete.
				c.activateLocked(localCand)
				c.retireOldLocked(sess.oldSAID)
			default:
				// Response still in flight; HandleCreateResponse activates it.
			}
		}
		if peerCand != nil && peerCand.state != StateDeleted {
			peerCand.winner = false
			peerCand.state = StateDeletePending
		}
		return
	}

	// The peer-initiated exchange is the winner.
	if peerCand != nil && peerCand.state != StateDeleted {
		peerCand.winner = true
		if c.tombstoneHitLocked(peerCand) {
			peerCand.state = StateDeletePending
		} else {
			c.activateLocked(peerCand)
		}
	}
	if localCand != nil && localCand.state != StateDeleted {
		// Mark our newly created SA as pending deletion even if its response
		// was processed early and it was briefly carrying traffic.
		localCand.winner = false
		localCand.state = StateDeletePending
	}
}

// reapLocked emits DELETE messages for every SA marked StateDeletePending that
// has not yet had its DELETE emitted. Sorted by SA id for deterministic output.
func (c *Coordinator) reapLocked(actions *[]*Message) {
	var due []*ChildSA
	for _, sa := range c.saByID {
		if sa.state == StateDeletePending && !sa.deleteEmitted {
			due = append(due, sa)
		}
	}
	sort.Slice(due, func(i, j int) bool { return due[i].id < due[j].id })
	for _, sa := range due {
		c.emitDeleteLocked(sa, actions)
	}
}

func (c *Coordinator) emitDeleteLocked(sa *ChildSA, actions *[]*Message) {
	exchangeID := c.nextExchangeIDLocked()
	spis := []SPI{sa.localSPI}
	if sa.remoteSPI != 0 {
		spis = append(spis, sa.remoteSPI)
	}
	msg := &Message{Kind: MessageDelete, ExchangeID: exchangeID, DeleteSPIs: spis}
	c.pendingDelete[exchangeID] = &pendingDelete{saID: sa.id, spis: append([]SPI(nil), spis...)}
	sa.deleteEmitted = true
	sa.outboundClosed = true
	*actions = append(*actions, msg)
	c.logLocked(EventDeleteSent,
		fmt.Sprintf("DELETE exchange=%d for SA %d SPIs=%v", exchangeID, sa.id, spis),
		sa.id, exchangeID, sa.localSPI, 0)
}

func (c *Coordinator) activateLocked(sa *ChildSA) {
	sa.state = StateActive
	sa.winner = true
	c.activeID = sa.id
	c.logLocked(EventSAActivated, fmt.Sprintf("SA %d activated as traffic winner", sa.id), sa.id, sa.exchangeID, sa.localSPI, 0)
}

func (c *Coordinator) retireOldLocked(oldSAID uint64) {
	old := c.saByID[oldSAID]
	if old != nil && old.state == StateActive {
		old.state = StateDeletePending
	}
}

func (c *Coordinator) newSALocked() *ChildSA {
	c.nextSAID++
	sa := &ChildSA{id: c.nextSAID}
	c.saByID[sa.id] = sa
	return sa
}

func (c *Coordinator) nextExchangeIDLocked() uint64 {
	c.nextExchangeID++
	return c.nextExchangeID
}

func (c *Coordinator) nextSessionIDLocked() uint64 {
	c.nextSessionID++
	return c.nextSessionID
}

func (c *Coordinator) allocateSPILocked() SPI {
	return c.cfg.AllocateSPI()
}

func (c *Coordinator) resolveSPILocked(spi SPI) *ChildSA {
	if sa := c.byLocalSPI[spi]; sa != nil {
		return sa
	}
	return c.byRemoteSPI[spi]
}

// resolveControlSPILocked resolves an SPI carried by a control message
// (REKEY_SA / CREATE exchange). Live maps are authoritative for the data
// plane; if the SA pair has already been torn down and unbound (for example
// when a crossing rekey request arrives after the local winner response
// completed and the old SA was reaped), the permanent SPI history still finds
// the record so arbitration can be applied to the surviving lineage.
func (c *Coordinator) resolveControlSPILocked(spi SPI) *ChildSA {
	if sa := c.resolveSPILocked(spi); sa != nil {
		return sa
	}
	if id, ok := c.spiHistory[spi]; ok {
		return c.saByID[id]
	}
	return nil
}

func (c *Coordinator) spiBoundLocked(spi SPI) bool {
	if _, ok := c.byLocalSPI[spi]; ok {
		return true
	}
	_, ok := c.byRemoteSPI[spi]
	return ok
}

func (c *Coordinator) tombstoneHitLocked(sa *ChildSA) bool {
	if _, ok := c.tombstones[sa.localSPI]; ok {
		return true
	}
	return sa.remoteSPI != 0 && func() bool {
		_, ok := c.tombstones[sa.remoteSPI]
		return ok
	}()
}

func (c *Coordinator) unbindLocked(sa *ChildSA) {
	if current := c.byLocalSPI[sa.localSPI]; current == sa {
		delete(c.byLocalSPI, sa.localSPI)
	}
	if sa.remoteSPI != 0 {
		if current := c.byRemoteSPI[sa.remoteSPI]; current == sa {
			delete(c.byRemoteSPI, sa.remoteSPI)
		}
	}
}

func (c *Coordinator) logLocked(typ EventType, message string, saID, exchangeID uint64, spi SPI, winner Side) {
	if !c.cfg.EnableEventLog {
		return
	}
	c.events = append(c.events, Event{
		Type:       typ,
		Message:    message,
		SAID:       saID,
		ExchangeID: exchangeID,
		SPI:        spi,
		Winner:     winner,
	})
}
