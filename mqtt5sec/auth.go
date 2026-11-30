package mqtt5sec

import "errors"

// Connection-level enhanced-authentication gate states.
const (
	ConnStateNew           = "new"
	ConnStateAuthContinue  = "auth-continue"
	ConnStateAuthenticated = "authenticated"
	ConnStateFailed        = "failed"
)

var (
	// ErrNotAuthenticated is returned when a business packet arrives before
	// the enhanced-authentication exchange reaches Authenticated. The host
	// must treat this as an immediate disconnect.
	ErrNotAuthenticated = errors.New("mqtt5sec: business packet before enhanced authentication completed")
	// ErrUnexpectedPacket rejects a control packet invalid for the state.
	ErrUnexpectedPacket = errors.New("mqtt5sec: unexpected packet for authentication state")
	// ErrAuthMethodRequired rejects a CONNECT without an AuthenticationMethod.
	ErrAuthMethodRequired = errors.New("mqtt5sec: CONNECT must carry an AuthenticationMethod")
	// ErrAuthMethodMismatch rejects an unsupported/changed auth method.
	ErrAuthMethodMismatch = errors.New("mqtt5sec: authentication method mismatch")
	// ErrAuthReason rejects an AUTH packet whose reason code is not expected.
	ErrAuthReason = errors.New("mqtt5sec: unexpected AUTH reason code")
	// ErrGateClosed rejects any input after the gate has failed/completed.
	ErrGateClosed = errors.New("mqtt5sec: authentication gate is no longer open")
)

// AuthResponse tells the host what to send back. Data is the outbound
// Authentication Data; Reason is the AUTH reason code (0x18 continue /
// 0x00 success).
type AuthResponse struct {
	Reason byte
	Data   []byte
}

// ConnectionAuth enforces the strict MQTT 5.0 enhanced-authentication state
// machine for one connection and drives the inner SCRAM-SHA-256 exchange.
type ConnectionAuth struct {
	state         string
	authenticator *SCRAMAuthenticator
	session       *ServerSession
}

// NewConnectionAuth builds a gate bound to a SCRAM-SHA-256 authenticator.
func NewConnectionAuth(a *SCRAMAuthenticator) *ConnectionAuth {
	return &ConnectionAuth{state: ConnStateNew, authenticator: a}
}

// State returns the current connection gate state.
func (c *ConnectionAuth) State() string { return c.state }

// IsAuthenticated reports whether business traffic is now allowed.
func (c *ConnectionAuth) IsAuthenticated() bool { return c.state == ConnStateAuthenticated }

// HandlePacket feeds one decoded packet through the gate. It returns an
// outbound AuthResponse for messages the host must send, or an error for any
// protocol/security violation. On error the gate moves to Failed and the host
// must disconnect the client.
func (c *ConnectionAuth) HandlePacket(p *Packet) (*AuthResponse, error) {
	if c.state == ConnStateFailed || c.state == ConnStateAuthenticated {
		return nil, ErrGateClosed
	}

	switch c.state {
	case ConnStateNew:
		return c.handleNew(p)
	case ConnStateAuthContinue:
		return c.handleContinue(p)
	default:
		return nil, ErrUnexpectedPacket
	}
}

func (c *ConnectionAuth) handleNew(p *Packet) (*AuthResponse, error) {
	// Only a CONNECT may open a connection. Everything else is rejected.
	if p.Type != TypeConnect || p.Connect == nil {
		c.fail()
		return nil, c.rejectBusiness(p)
	}
	cp := p.Connect
	if cp.Properties == nil || cp.Properties.AuthenticationMethod == "" {
		c.fail()
		return nil, ErrAuthMethodRequired
	}
	if cp.Properties.AuthenticationMethod != SCRAMSHA256 {
		c.fail()
		return nil, ErrAuthMethodMismatch
	}

	session, serverFirst, err := c.authenticator.Start(string(cp.Properties.AuthenticationData))
	if err != nil {
		c.fail()
		return nil, err
	}
	c.session = session
	c.state = ConnStateAuthContinue
	return &AuthResponse{Reason: ReasonContinueAuth, Data: serverFirst}, nil
}

func (c *ConnectionAuth) handleContinue(p *Packet) (*AuthResponse, error) {
	// After CONNECT, the only legal input while unauthenticated is an AUTH
	// carrying the client-final message with reason Continue Authentication.
	if p.Type != TypeAuth || p.Auth == nil {
		c.fail()
		return nil, c.rejectBusiness(p)
	}
	ap := p.Auth
	if ap.ReasonCode != ReasonContinueAuth {
		c.fail()
		return nil, ErrAuthReason
	}
	if ap.Properties == nil ||
		ap.Properties.AuthenticationMethod != SCRAMSHA256 {
		c.fail()
		return nil, ErrAuthMethodMismatch
	}

	serverFinal, err := c.session.HandleClientFinal(string(ap.Properties.AuthenticationData))
	if err != nil {
		c.fail()
		return nil, err
	}
	c.state = ConnStateAuthenticated
	return &AuthResponse{Reason: ReasonSuccess, Data: serverFinal}, nil
}

// rejectBusiness maps non-AUTH traffic during authentication to the explicit
// ErrNotAuthenticated so hosts can log and disconnect.
func (c *ConnectionAuth) rejectBusiness(p *Packet) error {
	switch p.Type {
	case TypePublish, TypeSubscribe, TypeUnsub, TypePuback,
		TypePubrec, TypePubrel, TypePubcomp, TypePingreq:
		return ErrNotAuthenticated
	default:
		return ErrUnexpectedPacket
	}
}

func (c *ConnectionAuth) fail() { c.state = ConnStateFailed }

// Session exposes the inner SCRAM session (nil until CONNECT is accepted).
func (c *ConnectionAuth) Session() *ServerSession { return c.session }
