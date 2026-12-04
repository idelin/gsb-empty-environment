package ice

import (
	"crypto/rand"
	"errors"
	"fmt"
	"hash/fnv"
	"sync"
	"time"
)

// Packet is one STUN packet plus its observed/source and destination endpoints.
type Packet struct {
	Data        []byte
	Source      Endpoint
	Destination Endpoint
}

// PacketSink delivers encoded STUN packets to the transport engine.
type PacketSink interface {
	SendPacket(Packet) error
}

// PacketSinkFunc adapts a function to PacketSink.
type PacketSinkFunc func(Packet) error

// SendPacket implements PacketSink.
func (f PacketSinkFunc) SendPacket(packet Packet) error {
	return f(packet)
}

// ErrNoSink is returned when an engine must emit a packet but has no sink.
var ErrNoSink = errors.New("ice: packet sink is not configured")

// EngineConfig configures an embeddable ICE check-list engine.
type EngineConfig struct {
	StreamID         string
	Role             Role
	TieBreaker       uint64
	LocalCandidates  []Candidate
	RemoteCandidates []Candidate
	Sink             PacketSink
	Clock            func() time.Time
	TransactionID    func() [12]byte
}

// EngineEvent is an observable state-machine event for diagnostics and tests.
type EngineEvent struct {
	Time               time.Time
	Type               string
	PairID             string
	Role               Role
	TieBreaker         uint64
	Code               int
	IsNewPeerReflexive bool
	Message            string
}

// RoleConflict describes the deterministic Tie-Breaker decision.
type RoleConflict struct {
	Conflict         bool
	SendError487     bool
	SwitchedRole     bool
	NewRole          Role
	LocalTieBreaker  uint64
	RemoteTieBreaker uint64
}

type pendingCheck struct {
	PairID       string
	UseCandidate bool
	StartedAt    time.Time
}

// Engine owns one ICE Check List and its STUN request/response transactions.
type Engine struct {
	config    EngineConfig
	checkList *CheckList
	sink      PacketSink
	mu        sync.Mutex
	pending   map[[12]byte]pendingCheck
	events    []EngineEvent
	clock     func() time.Time
	newTxID   func() [12]byte
}

// NewEngine builds the Check List and initializes the engine.
func NewEngine(config EngineConfig) (*Engine, error) {
	clock := config.Clock
	if clock == nil {
		clock = time.Now
	}
	newTransactionID := config.TransactionID
	if newTransactionID == nil {
		newTransactionID = randomTransactionID
	}
	tieBreaker := config.TieBreaker
	if tieBreaker == 0 {
		tieBreaker = randomUint64()
	}
	config.TieBreaker = tieBreaker
	if config.Role == "" {
		config.Role = RoleControlling
	}

	checkList, err := NewCheckList(CheckListConfig{
		StreamID:   config.StreamID,
		Role:       config.Role,
		TieBreaker: tieBreaker,
	}, config.LocalCandidates, config.RemoteCandidates)
	if err != nil {
		return nil, err
	}

	return &Engine{
		config:    config,
		checkList: checkList,
		sink:      config.Sink,
		pending:   make(map[[12]byte]pendingCheck),
		clock:     clock,
		newTxID:   newTransactionID,
	}, nil
}

// CheckList exposes the underlying state machine.
func (e *Engine) CheckList() *CheckList {
	return e.checkList
}

// Role returns the current local role.
func (e *Engine) Role() Role {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.config.Role
}

// TieBreaker returns the local 64-bit Tie-Breaker.
func (e *Engine) TieBreaker() uint64 {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.config.TieBreaker
}

// Events returns a copy of recorded engine events.
func (e *Engine) Events() []EngineEvent {
	e.mu.Lock()
	defer e.mu.Unlock()
	result := make([]EngineEvent, len(e.events))
	copy(result, e.events)
	return result
}

// PendingTransactionCount returns the number of outstanding STUN checks.
func (e *Engine) PendingTransactionCount() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	return len(e.pending)
}

// SendNextCheck schedules the highest-priority triggered or ordinary Waiting
// pair and sends its STUN Binding Request.
func (e *Engine) SendNextCheck() error {
	e.mu.Lock()
	pairID, ok := e.checkList.NextEligiblePairID()
	if !ok {
		e.mu.Unlock()
		return ErrNoEligibleCheck
	}
	packet, err := e.buildCheckLocked(pairID, false, NominationRegular)
	e.mu.Unlock()
	if err != nil {
		return err
	}
	return e.sendPacket(packet)
}

// SendCheck sends an ordinary check for an explicit pair.
func (e *Engine) SendCheck(pairID string) error {
	e.mu.Lock()
	packet, err := e.buildCheckLocked(pairID, false, NominationRegular)
	e.mu.Unlock()
	if err != nil {
		return err
	}
	return e.sendPacket(packet)
}

// SendRegularNomination sends a USE-CANDIDATE nomination request for a pair
// that is already Succeeded.
func (e *Engine) SendRegularNomination(pairID string) error {
	e.mu.Lock()
	packet, err := e.buildCheckLocked(pairID, true, NominationRegular)
	e.mu.Unlock()
	if err != nil {
		return err
	}
	return e.sendPacket(packet)
}

// SendAggressiveNomination sends a USE-CANDIDATE check for a Waiting pair.
func (e *Engine) SendAggressiveNomination(pairID string) error {
	e.mu.Lock()
	packet, err := e.buildCheckLocked(pairID, true, NominationAggressive)
	e.mu.Unlock()
	if err != nil {
		return err
	}
	return e.sendPacket(packet)
}

// StartAggressiveNomination sends an aggressive nomination on the highest
// priority Waiting pair.
func (e *Engine) StartAggressiveNomination() (string, error) {
	for _, info := range e.checkList.PairInfos() {
		if info.State == PairWaiting {
			if err := e.SendAggressiveNomination(info.ID); err != nil {
				return "", err
			}
			return info.ID, nil
		}
	}
	return "", ErrNoEligibleCheck
}

// HandlePacket parses and processes one inbound STUN packet. For a Binding
// Request it returns the reply message; for responses it updates the state
// machine and returns nil.
func (e *Engine) HandlePacket(packet Packet) (*STUNMessage, error) {
	message, err := ParseSTUNMessage(packet.Data)
	if err != nil {
		return nil, err
	}

	e.mu.Lock()
	defer e.mu.Unlock()
	switch message.Type {
	case StunBindingRequest:
		return e.handleBindingRequestLocked(packet, message)
	case StunBindingSuccessResponse, StunBindingErrorResponse:
		return nil, e.handleBindingResponseLocked(message)
	default:
		return nil, fmt.Errorf("ice: unsupported STUN message type %#x", message.Type)
	}
}

// Receive processes a packet and sends any STUN reply through the sink.
func (e *Engine) Receive(packet Packet) error {
	reply, err := e.HandlePacket(packet)
	if err != nil || reply == nil {
		return err
	}
	data, err := reply.Encode()
	if err != nil {
		return err
	}
	if e.sink == nil {
		return ErrNoSink
	}
	return e.sink.SendPacket(Packet{
		Data:        data,
		Source:      packet.Destination,
		Destination: packet.Source,
	})
}

func (e *Engine) buildCheckLocked(pairID string, useCandidate bool, mode NominationMode) (*Packet, error) {
	if useCandidate && e.config.Role != RoleControlling {
		return nil, fmt.Errorf("ice: USE-CANDIDATE nomination is only sent by the Controlling role")
	}
	if useCandidate {
		if err := e.checkList.RequestNomination(pairID, mode); err != nil {
			return nil, err
		}
		pair, ok := e.checkList.PairByID(pairID)
		if !ok {
			return nil, fmt.Errorf("ice: unknown candidate pair %q", pairID)
		}
		if pair.State == PairWaiting {
			if _, err := e.checkList.BeginCheck(pairID); err != nil {
				return nil, err
			}
		} else if pair.State != PairSucceeded {
			return nil, fmt.Errorf("ice: nomination pair %s", pair.State)
		}
	} else if _, err := e.checkList.BeginCheck(pairID); err != nil {
		return nil, err
	}

	pair, ok := e.checkList.PairByID(pairID)
	if !ok {
		return nil, fmt.Errorf("ice: unknown candidate pair %q", pairID)
	}
	transactionID := e.newTxID()
	message := NewBindingRequest(transactionID)
	message.AddUint32(attrPriority, pair.Local.Priority)
	message.AddRoleAttribute(e.config.Role, e.config.TieBreaker)
	if useCandidate {
		message.AddUseCandidate()
	}
	data, err := message.Encode()
	if err != nil {
		return nil, err
	}
	e.pending[transactionID] = pendingCheck{
		PairID:       pairID,
		UseCandidate: useCandidate,
		StartedAt:    e.clock(),
	}
	return &Packet{
		Data:        data,
		Source:      pair.Local.Endpoint(),
		Destination: pair.Remote.Endpoint(),
	}, nil
}

func (e *Engine) sendPacket(packet *Packet) error {
	if e.sink == nil {
		return ErrNoSink
	}
	return e.sink.SendPacket(*packet)
}

func (e *Engine) handleBindingRequestLocked(packet Packet, message *STUNMessage) (*STUNMessage, error) {
	requestRole, remoteTieBreaker, hasRole := message.RoleAttribute()
	conflict := e.resolveRoleConflictLocked(requestRole, remoteTieBreaker, hasRole)
	if conflict.SendError487 {
		e.checkList.SetRole(e.config.Role)
		reply := NewBindingErrorResponse(message.TransactionID, 487, "Role Conflict")
		reply.AddRoleAttribute(e.config.Role, e.config.TieBreaker)
		e.recordEventLocked(EngineEvent{
			Time:       e.clock(),
			Type:       "role_conflict_487",
			Role:       e.config.Role,
			TieBreaker: e.config.TieBreaker,
			Code:       487,
			Message:    "role conflict resolved by local tie-breaker",
		})
		return reply, nil
	}
	if conflict.SwitchedRole {
		e.recordEventLocked(EngineEvent{
			Time:       e.clock(),
			Type:       "role_switch",
			Role:       conflict.NewRole,
			TieBreaker: e.config.TieBreaker,
			Message:    "local role changed after tie-breaker comparison",
		})
	}

	pair, isNewPeerReflexive, err := e.learnPairLocked(packet, message)
	if err != nil {
		return nil, err
	}
	if isNewPeerReflexive {
		e.recordEventLocked(EngineEvent{
			Time:               e.clock(),
			Type:               "peer_reflexive_discovered",
			PairID:             pair.ID,
			IsNewPeerReflexive: true,
			Message:            "inbound source created a peer-reflexive candidate",
		})
	}

	if message.HasUseCandidate() {
		if _, _, err := e.checkList.ConfirmNomination(pair.ID); err != nil {
			return nil, err
		}
		e.recordEventLocked(EngineEvent{
			Time:    e.clock(),
			Type:    "nomination_received",
			PairID:  pair.ID,
			Role:    e.config.Role,
			Message: "USE-CANDIDATE confirmed by receiver",
		})
	}

	if err := e.checkList.EnqueueTriggered(pair.ID); err != nil {
		return nil, err
	}
	e.recordEventLocked(EngineEvent{
		Time:    e.clock(),
		Type:    "triggered_check_queued",
		PairID:  pair.ID,
		Message: "inbound check enqueued high-priority triggered check",
	})

	reply, err := NewBindingSuccessResponse(message.TransactionID, packet.Source)
	if err != nil {
		return nil, err
	}
	return reply, nil
}

func (e *Engine) handleBindingResponseLocked(message *STUNMessage) error {
	pending, ok := e.pending[message.TransactionID]
	if !ok {
		return nil
	}
	delete(e.pending, message.TransactionID)

	if message.Type == StunBindingErrorResponse {
		code, _, _ := message.ErrorCode()
		if code == 487 {
			if requestRole, remoteTieBreaker, hasRole := message.RoleAttribute(); hasRole {
				conflict := e.resolveRoleConflictLocked(requestRole, remoteTieBreaker, true)
				if conflict.SwitchedRole {
					e.recordEventLocked(EngineEvent{
						Time:       e.clock(),
						Type:       "role_switch",
						Role:       conflict.NewRole,
						TieBreaker: e.config.TieBreaker,
						Message:    "role changed after receiving 487 Role Conflict",
					})
				}
			}
			if err := e.checkList.RequeueAfterRoleConflict(pending.PairID); err != nil {
				return err
			}
			e.recordEventLocked(EngineEvent{
				Time:    e.clock(),
				Type:    "role_conflict_487_received",
				PairID:  pending.PairID,
				Code:    487,
				Message: "487 Role Conflict handled; pair requeued and priorities recomputed",
			})
			return nil
		}
		if _, err := e.checkList.MarkFailed(pending.PairID); err != nil {
			return err
		}
		e.recordEventLocked(EngineEvent{Time: e.clock(), Type: "check_failed", PairID: pending.PairID, Code: code})
		return nil
	}

	if _, _, err := e.checkList.MarkSucceeded(pending.PairID); err != nil {
		return err
	}
	if pending.UseCandidate {
		if _, _, err := e.checkList.ConfirmNomination(pending.PairID); err != nil {
			return err
		}
		e.recordEventLocked(EngineEvent{
			Time:    e.clock(),
			Type:    "nomination_confirmed",
			PairID:  pending.PairID,
			Message: "nomination request succeeded",
		})
	}
	e.recordEventLocked(EngineEvent{Time: e.clock(), Type: "check_succeeded", PairID: pending.PairID})
	return nil
}

func (e *Engine) resolveRoleConflictLocked(requestRole Role, remoteTieBreaker uint64, present bool) RoleConflict {
	result := RoleConflict{
		Conflict:         false,
		LocalTieBreaker:  e.config.TieBreaker,
		RemoteTieBreaker: remoteTieBreaker,
	}
	if !present || !requestRole.valid() || e.config.Role != requestRole {
		return result
	}
	result.Conflict = true

	if e.config.Role == RoleControlling {
		if e.config.TieBreaker >= remoteTieBreaker {
			result.SendError487 = true
			return result
		}
		e.switchRoleLocked(RoleControlled)
		result.SwitchedRole = true
		result.NewRole = RoleControlled
		return result
	}

	if e.config.TieBreaker >= remoteTieBreaker {
		e.switchRoleLocked(RoleControlling)
		result.SwitchedRole = true
		result.NewRole = RoleControlling
		return result
	}
	result.SendError487 = true
	return result
}

func (e *Engine) switchRoleLocked(newRole Role) {
	e.config.Role = newRole
	e.checkList.SetRole(newRole)
}

func (e *Engine) learnPairLocked(packet Packet, message *STUNMessage) (*Pair, bool, error) {
	if pair := e.checkList.FindInboundPair(packet.Source, packet.Destination); pair != nil {
		return pair, false, nil
	}
	if packet.Source.Address == "" || packet.Source.Port == 0 {
		return nil, false, fmt.Errorf("ice: inbound STUN packet has no usable source endpoint")
	}

	componentID := 1
	localPreference := uint32(65535)
	if priority, ok := message.Uint32Attribute(attrPriority); ok {
		componentTerm := priority & 0xff
		if componentTerm <= 255 {
			componentID = int(256 - componentTerm)
			if componentID < 1 {
				componentID = 1
			}
		}
		localPreference = (priority >> 8) & 0xffff
	}
	network := packet.Source.Network
	if network == "" {
		network = "udp"
	}
	hash := fnv.New64a()
	_, _ = hash.Write([]byte(endpointKey(packet.Source)))
	candidate := Candidate{
		Foundation:      fmt.Sprintf("prflx-%x", hash.Sum64()),
		StreamID:        e.checkList.StreamID,
		ComponentID:     componentID,
		Type:            CandidatePeerReflexive,
		Network:         network,
		Address:         packet.Source.Address,
		Port:            packet.Source.Port,
		TypePreference:  TypePreferencePeerReflexive,
		LocalPreference: localPreference,
		Priority:        CandidatePriority(TypePreferencePeerReflexive, localPreference, componentID),
	}
	return e.checkList.AddPeerReflexiveCandidate(candidate, packet.Destination)
}

func (e *Engine) recordEventLocked(event EngineEvent) {
	if event.Time.IsZero() {
		event.Time = e.clock()
	}
	e.events = append(e.events, event)
}

func randomTransactionID() [12]byte {
	var transactionID [12]byte
	if _, err := rand.Read(transactionID[:]); err != nil {
		panic(fmt.Sprintf("ice: cannot generate STUN transaction id: %v", err))
	}
	return transactionID
}

func randomUint64() uint64 {
	var value [8]byte
	if _, err := rand.Read(value[:]); err != nil {
		panic(fmt.Sprintf("ice: cannot generate tie-breaker: %v", err))
	}
	return uint64(value[0])<<56 | uint64(value[1])<<48 | uint64(value[2])<<40 | uint64(value[3])<<32 |
		uint64(value[4])<<24 | uint64(value[5])<<16 | uint64(value[6])<<8 | uint64(value[7])
}
