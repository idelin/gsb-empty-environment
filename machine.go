package hip

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/binary"
	"fmt"
	"io"
)

// Role is the base-exchange role of a Machine.
type Role uint8

const (
	RoleInitiator Role = iota
	RoleResponder
)

func (r Role) String() string {
	if r == RoleInitiator {
		return "initiator"
	}
	if r == RoleResponder {
		return "responder"
	}
	return fmt.Sprintf("Role(%d)", uint8(r))
}

// State is the base-exchange state.
type State uint8

const (
	StateInit State = iota
	StateI1Sent
	StateR1Sent
	StateI2Sent
	StateEstablished
)

func (s State) String() string {
	switch s {
	case StateInit:
		return "INIT"
	case StateI1Sent:
		return "I1-SENT"
	case StateR1Sent:
		return "R1-SENT"
	case StateI2Sent:
		return "I2-SENT"
	case StateEstablished:
		return "ESTABLISHED"
	default:
		return fmt.Sprintf("State(%d)", uint8(s))
	}
}

const (
	DefaultPuzzleDifficulty uint8 = 8
	DefaultMaxDifficulty    uint8 = 24
	DefaultPuzzleLifetime   uint8 = 10
)

// Config controls a Machine. Only PrivateKey is mandatory. A fresh
// PuzzleSecret is generated when the responder is created, which allows
// puzzle challenges and R1_COUNTERs to be validated without retaining
// per-I1 challenge state.
type Config struct {
	PrivateKey *ecdsa.PrivateKey
	PeerHIT    *HIT
	Random     io.Reader

	PuzzleDifficulty    uint8
	MinPuzzleDifficulty uint8
	MaxPuzzleDifficulty uint8
	PuzzleLifetime      uint8
	PuzzleSecret        []byte
	R1CounterStart      uint64
	MaxSolveAttempts    uint64
}

// Machine implements the HIPv2 base exchange and UPDATE state machine.
type Machine struct {
	Role  Role
	State State

	Local *HostIdentity

	PeerHIT           HIT
	HasPeerHIT        bool
	PeerHostID        []byte
	PeerPublicKey     *ecdsa.PublicKey
	PeerDiffieHellman []byte

	Keys *KeySet

	LastPeerR1Counter   uint64
	LastIssuedR1Counter uint64
	LastUpdateID        uint64
	LastSentUpdateID    uint64

	puzzle          Puzzle
	puzzleValid     bool
	consumedPuzzles map[string]struct{}

	nextUpdateID uint64

	rng                 io.Reader
	puzzleDifficulty    uint8
	minPuzzleDifficulty uint8
	maxPuzzleDifficulty uint8
	puzzleLifetime      uint8
	puzzleSecret        []byte
	r1Counter           uint64
	maxSolveAttempts    uint64
}

// NewInitiator creates an initiator with the supplied identity.
func NewInitiator(cfg Config) (*Machine, error) {
	return newMachine(RoleInitiator, cfg)
}

// NewResponder creates a responder with the supplied identity.
func NewResponder(cfg Config) (*Machine, error) {
	return newMachine(RoleResponder, cfg)
}

// NewMachine creates a state machine for an explicit role.
func NewMachine(role Role, cfg Config) (*Machine, error) {
	if role != RoleInitiator && role != RoleResponder {
		return nil, fmt.Errorf("hip: invalid role %d", role)
	}
	return newMachine(role, cfg)
}

func newMachine(role Role, cfg Config) (*Machine, error) {
	if cfg.PrivateKey == nil {
		return nil, fmt.Errorf("hip: Config.PrivateKey is required")
	}
	id, err := NewHostIdentity(cfg.PrivateKey)
	if err != nil {
		return nil, err
	}
	difficulty := cfg.PuzzleDifficulty
	if difficulty == 0 {
		difficulty = DefaultPuzzleDifficulty
	}
	maxDifficulty := cfg.MaxPuzzleDifficulty
	if maxDifficulty == 0 {
		maxDifficulty = DefaultMaxDifficulty
	}
	if difficulty > maxDifficulty {
		return nil, fmt.Errorf("%w: difficulty %d exceeds maximum %d", ErrPuzzleDifficulty, difficulty, maxDifficulty)
	}
	if cfg.MinPuzzleDifficulty > difficulty {
		return nil, fmt.Errorf("%w: minimum difficulty %d exceeds configured difficulty %d", ErrPuzzleDifficulty, cfg.MinPuzzleDifficulty, difficulty)
	}
	lifetime := cfg.PuzzleLifetime
	if lifetime == 0 {
		lifetime = DefaultPuzzleLifetime
	}
	rng := cfg.Random
	if rng == nil {
		rng = rand.Reader
	}
	secret := append([]byte(nil), cfg.PuzzleSecret...)
	if len(secret) == 0 {
		secret = make([]byte, 32)
		if _, err := io.ReadFull(rng, secret); err != nil {
			return nil, err
		}
	}
	counter := cfg.R1CounterStart
	if counter == 0 {
		counter = 1
	}
	m := &Machine{
		Role:                role,
		State:               StateInit,
		Local:               id,
		consumedPuzzles:     make(map[string]struct{}),
		nextUpdateID:        1,
		rng:                 rng,
		puzzleDifficulty:    difficulty,
		minPuzzleDifficulty: cfg.MinPuzzleDifficulty,
		maxPuzzleDifficulty: maxDifficulty,
		puzzleLifetime:      lifetime,
		puzzleSecret:        secret,
		r1Counter:           counter - 1,
		maxSolveAttempts:    cfg.MaxSolveAttempts,
	}
	if cfg.PeerHIT != nil {
		m.PeerHIT = *cfg.PeerHIT
		m.HasPeerHIT = true
	}
	return m, nil
}

// Start creates I1. It is valid only for an initiator in StateInit.
func (m *Machine) Start() (*Packet, error) {
	if m.Role != RoleInitiator {
		return nil, ErrInvalidState
	}
	if m.State != StateInit {
		return nil, fmt.Errorf("%w: Start in %s", ErrInvalidState, m.State)
	}
	var receiver HIT
	if m.HasPeerHIT {
		receiver = m.PeerHIT
	}
	p := NewPacket(PacketI1, m.Local.HIT, receiver)
	p.SetParameter(ParamHITSuiteList, []byte{HITSuiteECDSA_P256_SHA256})
	m.State = StateI1Sent
	return p, nil
}

// HandleI1 validates a trigger packet and creates R1. The responder does
// not allocate puzzle challenge state: the PUZZLE opaque value is a MAC
// binding the R1_COUNTER, I, K, and lifetime.
func (m *Machine) HandleI1(p *Packet) (*Packet, error) {
	if m.Role != RoleResponder {
		return nil, ErrInvalidState
	}
	if p == nil || p.PacketType != PacketI1 {
		return nil, fmt.Errorf("%w: expected I1", ErrInvalidState)
	}
	if err := validateParameterOrder(p.Parameters); err != nil {
		return nil, err
	}
	if m.State == StateEstablished {
		return nil, fmt.Errorf("%w: responder is established", ErrInvalidState)
	}
	if !p.ReceiverHIT.IsZero() && !hmacEqualHIT(p.ReceiverHIT, m.Local.HIT) {
		return nil, fmt.Errorf("%w: I1 receiver HIT", ErrBadHIT)
	}
	if p.SenderHIT.IsZero() || hmacEqualHIT(p.SenderHIT, m.Local.HIT) {
		return nil, ErrBadHIT
	}
	if err := ValidateORCHIDv2(p.SenderHIT, HITSuiteECDSA_P256_SHA256); err != nil {
		return nil, err
	}
	if m.HasPeerHIT && !hmacEqualHIT(p.SenderHIT, m.PeerHIT) {
		return nil, fmt.Errorf("%w: unexpected initiator HIT", ErrBadHIT)
	}

	m.r1Counter++
	if m.r1Counter == 0 {
		m.r1Counter = 1
	}
	var randomI [8]byte
	if _, err := io.ReadFull(m.rng, randomI[:]); err != nil {
		return nil, err
	}
	challenge := Puzzle{
		Difficulty: m.puzzleDifficulty,
		Lifetime:   m.puzzleLifetime,
		RandomI:    randomI,
	}
	challenge.Opaque = m.puzzleToken(m.r1Counter, challenge)
	puzzle := challenge

	public, err := EncodePublicKey(m.Local.PublicKey)
	if err != nil {
		return nil, err
	}
	dhValue, err := DiffieHellmanValue(DHGroupP256, public)
	if err != nil {
		return nil, err
	}
	r1 := NewPacket(PacketR1, m.Local.HIT, p.SenderHIT)
	r1.SetParameter(ParamR1Counter, R1Counter{Counter: m.r1Counter}.Marshal())
	r1.SetParameter(ParamPuzzle, puzzle.Marshal())
	r1.SetParameter(ParamDiffieHellman, dhValue)
	r1.SetParameter(ParamHostID, m.Local.HostID)
	r1.SetParameter(ParamHITSuiteList, []byte{HITSuiteECDSA_P256_SHA256})
	if err := SignPacket(r1, ParamHIPSignature2, m.Local.PrivateKey, m.rng); err != nil {
		return nil, err
	}

	m.PeerHIT = p.SenderHIT
	m.HasPeerHIT = true
	m.LastIssuedR1Counter = m.r1Counter
	m.puzzle = puzzle
	m.puzzleValid = true
	m.State = StateR1Sent
	return r1, nil
}

// HandleR1 validates R1, solves the puzzle, and creates I2.
func (m *Machine) HandleR1(p *Packet) (*Packet, error) {
	if m.Role != RoleInitiator {
		return nil, ErrInvalidState
	}
	if p == nil || p.PacketType != PacketR1 {
		return nil, fmt.Errorf("%w: expected R1", ErrInvalidState)
	}
	if err := validateParameterOrder(p.Parameters); err != nil {
		return nil, err
	}
	if m.State != StateI1Sent {
		return nil, fmt.Errorf("%w: R1 in %s", ErrInvalidState, m.State)
	}
	if !hmacEqualHIT(p.ReceiverHIT, m.Local.HIT) {
		return nil, fmt.Errorf("%w: R1 receiver HIT", ErrBadHIT)
	}
	if p.SenderHIT.IsZero() || hmacEqualHIT(p.SenderHIT, m.Local.HIT) {
		return nil, ErrBadHIT
	}
	if m.HasPeerHIT && !hmacEqualHIT(p.SenderHIT, m.PeerHIT) {
		return nil, fmt.Errorf("%w: unexpected responder HIT", ErrBadHIT)
	}
	if err := ValidateORCHIDv2(p.SenderHIT, HITSuiteECDSA_P256_SHA256); err != nil {
		return nil, err
	}

	hostIDParam, ok := p.Param(ParamHostID)
	if !ok {
		return nil, fmt.Errorf("%w: R1 HOST_ID", ErrMissingParameter)
	}
	pub, err := VerifyHostIDBinding(hostIDParam.Value, p.SenderHIT)
	if err != nil {
		return nil, err
	}
	counterParam, ok := p.Param(ParamR1Counter)
	if !ok {
		return nil, fmt.Errorf("%w: R1 R1_COUNTER", ErrMissingParameter)
	}
	counter, err := ParseR1Counter(counterParam.Value)
	if err != nil {
		return nil, err
	}
	if counter.Counter == 0 || counter.Counter <= m.LastPeerR1Counter {
		return nil, fmt.Errorf("%w: counter %d", ErrR1Counter, counter.Counter)
	}
	puzzleParam, ok := p.Param(ParamPuzzle)
	if !ok {
		return nil, fmt.Errorf("%w: R1 PUZZLE", ErrMissingParameter)
	}
	challenge, err := ParsePuzzle(puzzleParam.Value)
	if err != nil {
		return nil, err
	}
	if challenge.Difficulty > m.maxPuzzleDifficulty {
		return nil, fmt.Errorf("%w: K=%d exceeds local limit %d", ErrPuzzleDifficulty, challenge.Difficulty, m.maxPuzzleDifficulty)
	}
	if err := VerifyPacketSignature(p, ParamHIPSignature2, pub); err != nil {
		return nil, err
	}
	group, peerDH, err := ParseDiffieHellmanValue(mustParamValue(p, ParamDiffieHellman))
	if err != nil {
		return nil, err
	}
	if group != DHGroupP256 {
		return nil, fmt.Errorf("%w: unsupported DH group %d", ErrKeyAgreement, group)
	}
	peerPoint, err := DecodePublicKey(peerDH)
	if err != nil {
		return nil, err
	}

	attempts := m.maxSolveAttempts
	if attempts == 0 {
		shift := int(challenge.Difficulty) + 4
		if shift > 30 {
			shift = 30
		}
		attempts = uint64(1) << shift
	}
	solution, err := SolvePuzzle(challenge, m.Local.HIT, p.SenderHIT, m.rng, attempts)
	if err != nil {
		return nil, err
	}
	shared, err := ECDHSharedSecret(m.Local.PrivateKey, peerPoint)
	if err != nil {
		return nil, err
	}
	keys, err := DeriveKeys(shared, m.Local.HIT, p.SenderHIT)
	if err != nil {
		return nil, err
	}

	localPublic, err := EncodePublicKey(m.Local.PublicKey)
	if err != nil {
		return nil, err
	}
	dhValue, err := DiffieHellmanValue(DHGroupP256, localPublic)
	if err != nil {
		return nil, err
	}
	i2 := NewPacket(PacketI2, m.Local.HIT, p.SenderHIT)
	i2.SetParameter(ParamR1Counter, counter.Marshal())
	i2.SetParameter(ParamSolution, solution.Marshal())
	i2.SetParameter(ParamDiffieHellman, dhValue)
	i2.SetParameter(ParamHostID, m.Local.HostID)
	i2.SetParameter(ParamHITSuiteList, []byte{HITSuiteECDSA_P256_SHA256})
	if err := SignPacket(i2, ParamHIPSignature, m.Local.PrivateKey, m.rng); err != nil {
		return nil, err
	}

	m.LastPeerR1Counter = counter.Counter
	m.PeerHIT = p.SenderHIT
	m.HasPeerHIT = true
	m.PeerHostID = append([]byte(nil), hostIDParam.Value...)
	m.PeerPublicKey = pub
	m.PeerDiffieHellman = append([]byte(nil), peerDH...)
	m.Keys = keys
	m.puzzle = challenge
	m.puzzleValid = true
	m.State = StateI2Sent
	return i2, nil
}

// HandleI2 validates the puzzle proof and all authentication data, then
// creates R2. A solution can be consumed only once.
func (m *Machine) HandleI2(p *Packet) (*Packet, error) {
	if m.Role != RoleResponder {
		return nil, ErrInvalidState
	}
	if p == nil || p.PacketType != PacketI2 {
		return nil, fmt.Errorf("%w: expected I2", ErrInvalidState)
	}
	if err := validateParameterOrder(p.Parameters); err != nil {
		return nil, err
	}
	if !hmacEqualHIT(p.ReceiverHIT, m.Local.HIT) {
		return nil, fmt.Errorf("%w: I2 receiver HIT", ErrBadHIT)
	}
	if !m.HasPeerHIT || !hmacEqualHIT(p.SenderHIT, m.PeerHIT) {
		return nil, fmt.Errorf("%w: I2 sender HIT", ErrBadHIT)
	}

	counterParam, ok := p.Param(ParamR1Counter)
	if !ok {
		return nil, fmt.Errorf("%w: I2 R1_COUNTER", ErrMissingParameter)
	}
	counter, err := ParseR1Counter(counterParam.Value)
	if err != nil {
		return nil, err
	}
	solutionParam, ok := p.Param(ParamSolution)
	if !ok {
		return nil, fmt.Errorf("%w: I2 SOLUTION", ErrMissingParameter)
	}
	solution, err := ParseSolution(solutionParam.Value)
	if err != nil {
		return nil, err
	}
	if solution.Reserved != 0 {
		return nil, fmt.Errorf("%w: SOLUTION reserved byte is non-zero", ErrBadParameter)
	}
	consumedKey := puzzleConsumptionKey(counter.Counter, solution.RandomI, solution.RandomJ)
	if _, replay := m.consumedPuzzles[consumedKey]; replay {
		return nil, ErrPuzzleReplay
	}
	if m.State != StateR1Sent {
		return nil, fmt.Errorf("%w: I2 in %s", ErrInvalidState, m.State)
	}
	if counter.Counter != m.LastIssuedR1Counter {
		return nil, fmt.Errorf("%w: got %d, issued %d", ErrR1Counter, counter.Counter, m.LastIssuedR1Counter)
	}
	if solution.Difficulty < m.minPuzzleDifficulty || solution.Difficulty > m.maxPuzzleDifficulty {
		return nil, fmt.Errorf("%w: K=%d", ErrPuzzleDifficulty, solution.Difficulty)
	}
	if !m.verifyPuzzleToken(counter.Counter, solution) {
		return nil, ErrPuzzleSolution
	}
	if err := VerifyPuzzleHash(solution.RandomI, solution.RandomJ, solution.Difficulty, m.PeerHIT, m.Local.HIT); err != nil {
		return nil, err
	}

	hostIDParam, ok := p.Param(ParamHostID)
	if !ok {
		return nil, fmt.Errorf("%w: I2 HOST_ID", ErrMissingParameter)
	}
	pub, err := VerifyHostIDBinding(hostIDParam.Value, p.SenderHIT)
	if err != nil {
		return nil, err
	}
	if err := VerifyPacketSignature(p, ParamHIPSignature, pub); err != nil {
		return nil, err
	}
	group, peerDH, err := ParseDiffieHellmanValue(mustParamValue(p, ParamDiffieHellman))
	if err != nil {
		return nil, err
	}
	if group != DHGroupP256 {
		return nil, fmt.Errorf("%w: unsupported DH group %d", ErrKeyAgreement, group)
	}
	peerPoint, err := DecodePublicKey(peerDH)
	if err != nil {
		return nil, err
	}
	shared, err := ECDHSharedSecret(m.Local.PrivateKey, peerPoint)
	if err != nil {
		return nil, err
	}
	keys, err := DeriveKeys(shared, p.SenderHIT, m.Local.HIT)
	if err != nil {
		return nil, err
	}

	r2 := NewPacket(PacketR2, m.Local.HIT, p.SenderHIT)
	extra, err := parameterBytes(ParamHostID, m.Local.HostID)
	if err != nil {
		return nil, err
	}
	if err := AddHIPMAC(r2, ParamHIPMAC2, keys.ResponderToInitiatorIntegrity, extra); err != nil {
		return nil, err
	}
	if err := SignPacket(r2, ParamHIPSignature, m.Local.PrivateKey, m.rng); err != nil {
		return nil, err
	}

	m.consumedPuzzles[consumedKey] = struct{}{}
	m.PeerHostID = append([]byte(nil), hostIDParam.Value...)
	m.PeerPublicKey = pub
	m.PeerDiffieHellman = append([]byte(nil), peerDH...)
	m.Keys = keys
	m.State = StateEstablished
	return r2, nil
}

// HandleR2 verifies HMAC_2 before the more expensive ECDSA signature.
func (m *Machine) HandleR2(p *Packet) (*Packet, error) {
	if m.Role != RoleInitiator {
		return nil, ErrInvalidState
	}
	if p == nil || p.PacketType != PacketR2 {
		return nil, fmt.Errorf("%w: expected R2", ErrInvalidState)
	}
	if err := validateParameterOrder(p.Parameters); err != nil {
		return nil, err
	}
	if m.State != StateI2Sent {
		return nil, fmt.Errorf("%w: R2 in %s", ErrInvalidState, m.State)
	}
	if !hmacEqualHIT(p.ReceiverHIT, m.Local.HIT) {
		return nil, fmt.Errorf("%w: R2 receiver HIT", ErrBadHIT)
	}
	if !m.HasPeerHIT || !hmacEqualHIT(p.SenderHIT, m.PeerHIT) {
		return nil, fmt.Errorf("%w: R2 sender HIT", ErrBadHIT)
	}
	if m.Keys == nil || m.PeerPublicKey == nil {
		return nil, ErrSignatureKey
	}
	extra, err := parameterBytes(ParamHostID, m.PeerHostID)
	if err != nil {
		return nil, err
	}
	if err := VerifyHIPMAC(p, ParamHIPMAC2, m.Keys.ResponderToInitiatorIntegrity, extra); err != nil {
		return nil, err
	}
	if err := VerifyPacketSignature(p, ParamHIPSignature, m.PeerPublicKey); err != nil {
		return nil, err
	}
	m.State = StateEstablished
	return nil, nil
}

// Receive dispatches a packet to the appropriate state transition.
func (m *Machine) Receive(p *Packet) (*Packet, error) {
	if p == nil {
		return nil, ErrBadPacket
	}
	switch p.PacketType {
	case PacketI1:
		return m.HandleI1(p)
	case PacketR1:
		return m.HandleR1(p)
	case PacketI2:
		return m.HandleI2(p)
	case PacketR2:
		return m.HandleR2(p)
	case PacketUpdate:
		if err := m.HandleUpdate(p); err != nil {
			return nil, err
		}
		return nil, nil
	default:
		return nil, fmt.Errorf("%w: unsupported packet type %s", ErrInvalidState, p.PacketType)
	}
}

// CreateUpdate creates an authenticated UPDATE with the next local
// monotonic sequence number.
func (m *Machine) CreateUpdate(params ...Parameter) (*Packet, error) {
	seq := m.nextUpdateID
	return m.CreateUpdateWithSeq(seq, params...)
}

// CreateUpdateWithSeq creates an authenticated UPDATE with an explicit
// sequence number. Extra parameters must be ordered before HIP_MAC.
func (m *Machine) CreateUpdateWithSeq(seq uint64, params ...Parameter) (*Packet, error) {
	if m.Role != RoleInitiator && m.Role != RoleResponder {
		return nil, ErrInvalidState
	}
	if m.State != StateEstablished {
		return nil, fmt.Errorf("%w: UPDATE in %s", ErrInvalidState, m.State)
	}
	if m.Keys == nil || !m.HasPeerHIT {
		return nil, ErrInvalidState
	}
	if seq == 0 {
		return nil, fmt.Errorf("%w: UPDATE sequence must be non-zero", ErrUpdateReplay)
	}
	if seq > 0xffffffff {
		return nil, fmt.Errorf("%w: UPDATE sequence exceeds 32 bits", ErrBadParameter)
	}
	if seq <= m.LastSentUpdateID {
		return nil, fmt.Errorf("%w: outbound UPDATE sequence %d after %d", ErrUpdateReplay, seq, m.LastSentUpdateID)
	}
	p := NewPacket(PacketUpdate, m.Local.HIT, m.PeerHIT)
	p.SetParameter(ParamSeq, uint32Bytes(seq))
	for _, param := range params {
		if param.Type == ParamSeq || param.Type >= ParamHIPMAC {
			return nil, fmt.Errorf("%w: reserved UPDATE parameter type %d", ErrBadParameter, param.Type)
		}
		if _, exists := p.Param(param.Type); exists {
			return nil, fmt.Errorf("%w: duplicate UPDATE parameter %d", ErrBadParameter, param.Type)
		}
		p.SetParameter(param.Type, param.Value)
	}
	key := m.localUpdateKey()
	if err := AddHIPMAC(p, ParamHIPMAC, key, nil); err != nil {
		return nil, err
	}
	if err := SignPacket(p, ParamHIPSignature, m.Local.PrivateKey, m.rng); err != nil {
		return nil, err
	}
	if seq >= m.nextUpdateID {
		m.nextUpdateID = seq + 1
	}
	m.LastSentUpdateID = seq
	return p, nil
}

// HandleUpdate verifies HMAC-SHA-256 first, then ECDSA, and only then
// advances the peer's monotonic UPDATE sequence window.
func (m *Machine) HandleUpdate(p *Packet) error {
	if m.State != StateEstablished {
		return fmt.Errorf("%w: UPDATE in %s", ErrInvalidState, m.State)
	}
	if p == nil || p.PacketType != PacketUpdate {
		return fmt.Errorf("%w: expected UPDATE", ErrInvalidState)
	}
	if err := validateParameterOrder(p.Parameters); err != nil {
		return err
	}
	if !hmacEqualHIT(p.ReceiverHIT, m.Local.HIT) {
		return ErrBadHIT
	}
	if !m.HasPeerHIT || !hmacEqualHIT(p.SenderHIT, m.PeerHIT) {
		return ErrBadHIT
	}
	if m.Keys == nil || m.PeerPublicKey == nil {
		return ErrSignatureKey
	}
	seqParam, ok := p.Param(ParamSeq)
	if !ok || len(seqParam.Value) != 4 {
		return fmt.Errorf("%w: UPDATE SEQ", ErrMissingParameter)
	}
	seq := uint64(binary.BigEndian.Uint32(seqParam.Value))
	key := m.peerUpdateKey()
	if err := VerifyHIPMAC(p, ParamHIPMAC, key, nil); err != nil {
		return err
	}
	if err := VerifyPacketSignature(p, ParamHIPSignature, m.PeerPublicKey); err != nil {
		return err
	}
	if seq == 0 || seq <= m.LastUpdateID {
		return fmt.Errorf("%w: got %d, previous %d", ErrUpdateReplay, seq, m.LastUpdateID)
	}
	m.LastUpdateID = seq
	return nil
}

func (m *Machine) localUpdateKey() []byte {
	if m.Role == RoleInitiator {
		return m.Keys.InitiatorToResponderIntegrity
	}
	return m.Keys.ResponderToInitiatorIntegrity
}

func (m *Machine) peerUpdateKey() []byte {
	if m.Role == RoleInitiator {
		return m.Keys.ResponderToInitiatorIntegrity
	}
	return m.Keys.InitiatorToResponderIntegrity
}

func (m *Machine) puzzleToken(counter uint64, puzzle Puzzle) uint16 {
	digest := puzzleTokenDigest(m.puzzleSecret, counter, puzzle.RandomI, puzzle.Difficulty, puzzle.Lifetime)
	return binary.BigEndian.Uint16(digest[:2])
}

func (m *Machine) verifyPuzzleToken(counter uint64, solution Solution) bool {
	digest := puzzleTokenDigest(m.puzzleSecret, counter, solution.RandomI, solution.Difficulty, m.puzzleLifetime)
	expected := binary.BigEndian.Uint16(digest[:2])
	return subtle.ConstantTimeCompare([]byte{byte(expected >> 8), byte(expected)}, []byte{byte(solution.Opaque >> 8), byte(solution.Opaque)}) == 1
}

func puzzleTokenDigest(secret []byte, counter uint64, i [8]byte, k, lifetime uint8) [32]byte {
	h := sha256.New()
	h.Write([]byte("HIPv2 puzzle token"))
	var c [8]byte
	binary.BigEndian.PutUint64(c[:], counter)
	h.Write(c[:])
	h.Write(i[:])
	h.Write([]byte{k, lifetime})
	var out [32]byte
	copy(out[:], h.Sum(nil))
	return out
}

func puzzleConsumptionKey(counter uint64, i, j [8]byte) string {
	var buf [24]byte
	binary.BigEndian.PutUint64(buf[0:8], counter)
	copy(buf[8:16], i[:])
	copy(buf[16:24], j[:])
	return string(buf[:])
}

func parameterBytes(t ParameterType, value []byte) ([]byte, error) {
	return Parameter{Type: t, Value: value}.Marshal()
}

func mustParamValue(p *Packet, t ParameterType) []byte {
	param, ok := p.Param(t)
	if !ok {
		return nil
	}
	return param.Value
}

func uint32Bytes(v uint64) []byte {
	out := make([]byte, 4)
	binary.BigEndian.PutUint32(out, uint32(v))
	return out
}

func hmacEqualHIT(a, b HIT) bool {
	return subtle.ConstantTimeCompare(a[:], b[:]) == 1
}

// ConsumedPuzzleCount reports how many I2 puzzle solutions have been
// accepted by this responder.
func (m *Machine) ConsumedPuzzleCount() int { return len(m.consumedPuzzles) }

// PeerHostIdentity returns a copy of the peer's HOST_ID parameter value.
func (m *Machine) PeerHostIdentity() []byte {
	return append([]byte(nil), m.PeerHostID...)
}

// EqualKeyMaterial reports whether two machines derived identical key
// material. It is primarily useful for handshake verification.
func EqualKeyMaterial(a, b *Machine) bool {
	if a == nil || b == nil || a.Keys == nil || b.Keys == nil {
		return false
	}
	return bytes.Equal(a.Keys.Raw, b.Keys.Raw)
}
