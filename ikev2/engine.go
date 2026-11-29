package ikev2

import (
	"crypto/rand"
	"net"
	"sync"
	"time"
)

// State is the negotiation state recorded per IKE SA.
type State int

const (
	// StateNone means no IKE SA exists for the initiator SPI.
	StateNone State = iota
	// StateInit means IKE_SA_INIT completed and IKE_AUTH is expected next.
	StateInit
	// StateEstablished means IKE_AUTH completed; child SAs may be negotiated.
	StateEstablished
)

// HandleResult reports the outcome of processing one inbound request.
type HandleResult struct {
	// Response is the datagram to send back, or nil when no response is
	// produced at this layer.
	Response []byte
	// CookieChallenge is true when Response is a compact COOKIE Notify
	// challenge instead of a full IKE_SA_INIT reply.
	CookieChallenge bool
	// State is the negotiation state after processing the request.
	State State
}

type session struct {
	responderSPI [8]byte
	state        State
	windows      *ReplayPair
}

// Engine is the entry point used by the gateway negotiation engine. It is
// safe for concurrent use: the cookie generator and per-SA replay windows
// synchronize independently.
type Engine struct {
	mu         sync.RWMutex
	policy     Policy
	cookie     *StatelessCookie
	clock      func() time.Time
	windowSize int
	sessions   map[[8]byte]*session
	cookieTTL  time.Duration
}

// Option customizes an Engine at construction.
type Option func(*Engine) error

// WithPolicy overrides the default cryptographic baseline.
func WithPolicy(p Policy) Option {
	return func(e *Engine) error {
		e.policy = p
		return nil
	}
}

// WithCookieTTL sets the lifetime of issued stateless cookies.
func WithCookieTTL(ttl time.Duration) Option {
	return func(e *Engine) error {
		e.cookieTTL = ttl
		return nil
	}
}

// WithWindowSize sets the Message ID sliding-window depth (1..64).
func WithWindowSize(size int) Option {
	return func(e *Engine) error {
		e.windowSize = size
		return nil
	}
}

// WithClock injects a time source, primarily for deterministic tests.
func WithClock(now func() time.Time) Option {
	return func(e *Engine) error {
		e.clock = now
		return nil
	}
}

// NewEngine constructs an Engine with rotating-key cookie protection and the
// default security baseline.
func NewEngine(opts ...Option) (*Engine, error) {
	ttl := 30 * time.Second
	e := &Engine{
		policy:     DefaultPolicy(),
		windowSize: 64,
		sessions:   make(map[[8]byte]*session),
		cookieTTL:  ttl,
	}
	for _, opt := range opts {
		if err := opt(e); err != nil {
			return nil, err
		}
	}
	clock := e.clock
	if clock == nil {
		clock = time.Now
	}
	cookie, err := NewStatelessCookieWithClock(e.cookieTTL, clock)
	if err != nil {
		return nil, err
	}
	e.cookie = cookie
	return e, nil
}

// RotateCookieKeys rotates the HMAC keys used for cookie issuance. Cookies
// signed by the previous current key remain valid until expiry.
func (e *Engine) RotateCookieKeys() error {
	return e.cookie.Rotate()
}

// StateOf returns the current state associated with an initiator SPI.
func (e *Engine) StateOf(initiatorSPI [8]byte) State {
	e.mu.RLock()
	defer e.mu.RUnlock()
	if s, ok := e.sessions[initiatorSPI]; ok {
		return s.state
	}
	return StateNone
}

func isZeroSPI(spi [8]byte) bool {
	for _, b := range spi {
		if b != 0 {
			return false
		}
	}
	return true
}

func (e *Engine) buildCookieChallenge(m *Message, srcIP net.IP) (HandleResult, error) {
	data, err := e.cookie.Issue(m.Header.InitiatorSPI, srcIP)
	if err != nil {
		return HandleResult{}, err
	}
	body := EncodeNotify(NotifyCOOKIE, nil, data)
	h := Header{
		InitiatorSPI: m.Header.InitiatorSPI,
		Version:      Version,
		ExchangeType: ExchangeIKE_SA_INIT,
		// R=1 (response), I=1 (original initiator); responder SPI stays zero
		// because no state has been allocated for this peer.
		Flags:     FlagResponse | FlagInitiator,
		MessageID: m.Header.MessageID,
	}
	packet := BuildMessage(h, []Payload{{Type: PayloadNotify, Body: body}})
	return HandleResult{Response: packet, CookieChallenge: true}, nil
}

func newResponderSPI() ([8]byte, error) {
	var spi [8]byte
	for {
		if _, err := rand.Read(spi[:]); err != nil {
			return spi, err
		}
		if !isZeroSPI(spi) {
			return spi, nil
		}
	}
}

func (e *Engine) handleSAInit(m *Message, srcIP net.IP) (HandleResult, error) {
	// RFC 7296 2.6: the responder SPI of an IKE_SA_INIT request is zero.
	if !isZeroSPI(m.Header.ResponderSPI) {
		return HandleResult{}, ErrResponderSPINonZero
	}
	saPayloads := m.FindPayloads(PayloadSA)
	if len(saPayloads) == 0 {
		return HandleResult{}, ErrNoSA
	}
	sa, err := ParseSA(saPayloads[0].Body)
	if err != nil {
		return HandleResult{}, err
	}
	if err := e.policy.CheckSA(sa); err != nil {
		return HandleResult{}, err
	}

	if n, ok := m.FindNotify(NotifyCOOKIE); ok {
		var nonce []byte
		if np := m.FindPayloads(PayloadNonce); len(np) > 0 {
			nonce = np[0].Body
		}
		if err := e.cookie.Verify(m.Header.InitiatorSPI, srcIP, nonce, n.Data); err != nil {
			return HandleResult{}, err
		}
	} else {
		// First contact: answer with a compact COOKIE challenge and allocate
		// nothing. The response is intentionally tiny to cap amplification.
		return e.buildCookieChallenge(m, srcIP)
	}

	responderSPI, err := newResponderSPI()
	if err != nil {
		return HandleResult{}, err
	}
	e.mu.Lock()
	e.sessions[m.Header.InitiatorSPI] = &session{
		responderSPI: responderSPI,
		state:        StateInit,
		windows:      NewReplayPair(e.windowSize),
	}
	e.mu.Unlock()

	h := Header{
		InitiatorSPI: m.Header.InitiatorSPI,
		ResponderSPI: responderSPI,
		Version:      Version,
		ExchangeType: ExchangeIKE_SA_INIT,
		Flags:        FlagResponse | FlagInitiator,
		MessageID:    m.Header.MessageID,
	}
	return HandleResult{
		Response: BuildMessage(h, nil),
		State:    StateInit,
	}, nil
}

func validExchange(ex byte) bool {
	switch ex {
	case ExchangeIKE_SA_INIT, ExchangeIKE_AUTH, ExchangeCREATE_CHILD_SA, ExchangeINFORMATIONAL:
		return true
	}
	return false
}

// HandlePacket processes one inbound IKEv2 request datagram from srcIP. It
// performs parsing, cookie anti-amplification, downgrade gating, state
// transitions and Message ID replay protection.
func (e *Engine) HandlePacket(packet []byte, srcIP net.IP) (HandleResult, error) {
	m, err := ParseMessage(packet)
	if err != nil {
		return HandleResult{}, err
	}
	if m.Header.IsResponse() {
		return HandleResult{}, ErrUnexpectedResponse
	}
	if m.Header.Flags&FlagInitiator == 0 {
		return HandleResult{}, ErrBadFlags
	}
	if !validExchange(m.Header.ExchangeType) {
		return HandleResult{}, ErrBadExchange
	}
	if m.Header.ExchangeType == ExchangeIKE_SA_INIT {
		return e.handleSAInit(m, srcIP)
	}

	if isZeroSPI(m.Header.ResponderSPI) {
		return HandleResult{}, ErrResponderSPINonZero
	}
	e.mu.RLock()
	sess, ok := e.sessions[m.Header.InitiatorSPI]
	e.mu.RUnlock()
	if !ok {
		return HandleResult{}, ErrNoIKE
	}
	if sess.responderSPI != m.Header.ResponderSPI {
		return HandleResult{}, ErrNoIKE
	}
	// All later messages originate at the initiator peer; RFC 7296 2.3
	// requires independent per-direction Message ID windows.
	if err := sess.windows.CheckAndRecord(PeerInitiator, m.Header.MessageID); err != nil {
		return HandleResult{}, err
	}

	switch m.Header.ExchangeType {
	case ExchangeIKE_AUTH:
		if sess.state != StateInit {
			return HandleResult{}, ErrBadExchange
		}
		sess.state = StateEstablished
	case ExchangeCREATE_CHILD_SA, ExchangeINFORMATIONAL:
		if sess.state != StateEstablished {
			return HandleResult{}, ErrBadExchange
		}
	default:
		return HandleResult{}, ErrBadExchange
	}
	return HandleResult{State: sess.state}, nil
}
