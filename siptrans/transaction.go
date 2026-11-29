package siptrans

import (
	"errors"
	"fmt"
	"strings"
	"time"
)

// Default RFC 3261 timer bases.
const (
	DefaultT1 = 500 * time.Millisecond
	DefaultT2 = 4 * time.Second
	DefaultT4 = 5 * time.Second
	// DefaultTimerD is the wait in the INVITE client Completed state on
	// unreliable transports (RFC 3261 requires more than 32s).
	DefaultTimerD = 32*time.Second + DefaultT1
)

// Errors returned by the transaction layer.
var (
	ErrNoMagicCookie = errors.New("siptrans: top Via branch lacks the z9hG4bK magic cookie")
	ErrNoCSeqMethod  = errors.New("siptrans: message carries no CSeq method")
	ErrNoTransaction = errors.New("siptrans: no transaction matches the message")
	ErrDuplicateTx   = errors.New("siptrans: a transaction with this key already exists")
	ErrInvalidMethod = errors.New("siptrans: method not allowed for this transaction type")
)

// State is a transaction state machine state. The four state machines
// share the state names of RFC 3261 Section 17 plus the RFC 6026
// Accepted state.
type State int

const (
	StateCalling State = iota
	StateTrying
	StateProceeding
	StateCompleted
	StateConfirmed
	StateAccepted
	StateTerminated
)

func (s State) String() string {
	switch s {
	case StateCalling:
		return "Calling"
	case StateTrying:
		return "Trying"
	case StateProceeding:
		return "Proceeding"
	case StateCompleted:
		return "Completed"
	case StateConfirmed:
		return "Confirmed"
	case StateAccepted:
		return "Accepted"
	case StateTerminated:
		return "Terminated"
	default:
		return "Unknown"
	}
}

// Key is the RFC 3261 Section 17.1.3 / 17.2.3 transaction matching key:
// the branch parameter of the top Via (which must begin with the magic
// cookie), the sent-by of the top Via, and the CSeq method. Because an
// ACK to a non-2xx response carries CSeq method INVITE, it naturally
// keys onto the INVITE server transaction, while the end-to-end ACK to
// a 2xx carries a fresh branch and therefore never matches.
type Key struct {
	Branch string
	SentBy string
	Method string
}

func (k Key) String() string {
	return fmt.Sprintf("%s|%s|%s", k.Method, k.Branch, k.SentBy)
}

// keyFromMessage derives the transaction key of a message, enforcing
// the magic cookie check of RFC 3261 Section 17.1.3.
func keyFromMessage(m *Message) (Key, error) {
	if !strings.HasPrefix(m.Via.Branch, MagicCookie) {
		return Key{}, ErrNoMagicCookie
	}
	method := m.CSeq.Method
	if method == "" {
		if !m.IsRequest {
			return Key{}, ErrNoCSeqMethod
		}
		method = m.Method
	}
	if method == "" {
		return Key{}, ErrNoCSeqMethod
	}
	return Key{
		Branch: m.Via.Branch,
		SentBy: strings.ToLower(m.Via.SentBy),
		Method: strings.ToUpper(method),
	}, nil
}

// Tx is the common view of any of the four transaction kinds.
type Tx interface {
	Key() Key
	State() State
	Reliable() bool
	Request() *Message
}

// ClientTx is a client transaction as seen by the transaction user.
type ClientTx interface {
	Tx
	receiveResponse(resp *Message)
}

// ServerTx is a server transaction as seen by the transaction user.
type ServerTx interface {
	Tx
	receiveRequest(req *Message)
}

// Handler is the transaction user (TU) callback interface. All calls
// are made synchronously from Layer.Receive, the client transaction
// constructors, or Clock.Advance.
type Handler interface {
	// HandleRequest delivers an incoming request. tx is nil for
	// requests that belong to no transaction, in particular the
	// end-to-end ACK to a 2xx response.
	HandleRequest(tx ServerTx, req *Message)
	// HandleResponse delivers a response, including retransmitted 2xx
	// responses absorbed by the RFC 6026 Accepted state.
	HandleResponse(tx ClientTx, resp *Message)
	// HandleTimeout reports a fatal timer expiry (B, C, F or H). The
	// transaction is terminated before this call returns.
	HandleTimeout(tx Tx, timer TimerID)
	// HandleTransportError reports a failed transport send.
	HandleTransportError(tx Tx, err error)
	// HandleTerminated fires exactly once when a transaction leaves the
	// state machines and is removed from the layer.
	HandleTerminated(tx Tx)
}

// Transport abstracts the datagram/stream sender used by transactions.
type Transport interface {
	Send(m *Message) error
}

// Option configures a Layer.
type Option func(*Layer)

// WithT1 sets the T1 timer base (default 500ms).
func WithT1(d time.Duration) Option { return func(l *Layer) { l.t1 = d } }

// WithT2 sets the T2 retransmission cap (default 4s).
func WithT2(d time.Duration) Option { return func(l *Layer) { l.t2 = d } }

// WithT4 sets the T4 absorption window (default 5s).
func WithT4(d time.Duration) Option { return func(l *Layer) { l.t4 = d } }

// WithTimerD sets the INVITE client Completed wait used on unreliable
// transports (default 32s+T1).
func WithTimerD(d time.Duration) Option { return func(l *Layer) { l.timerD = d } }

// WithTimerC enables the optional proxy INVITE client transaction
// timeout (Timer C). Zero (default) disables it.
func WithTimerC(d time.Duration) Option { return func(l *Layer) { l.timerC = d } }

// WithAuto100Trying controls whether a new INVITE server transaction
// immediately emits a 100 Trying (default true, RFC 3261 17.2.1).
func WithAuto100Trying(on bool) Option { return func(l *Layer) { l.auto100 = on } }

// Layer is the SIP transaction layer: it owns the four state machines,
// routes messages by the Section 17.1.3 matching key and drives all
// timers from a single virtual Clock.
type Layer struct {
	clock     *Clock
	transport Transport
	handler   Handler

	t1, t2, t4 time.Duration
	timerD     time.Duration
	timerC     time.Duration
	auto100    bool

	clientTxs map[Key]ClientTx
	serverTxs map[Key]ServerTx
}

// NewLayer builds a transaction layer on top of a virtual clock.
func NewLayer(clock *Clock, tr Transport, h Handler, opts ...Option) *Layer {
	l := &Layer{
		clock:     clock,
		transport: tr,
		handler:   h,
		t1:        DefaultT1,
		t2:        DefaultT2,
		t4:        DefaultT4,
		timerD:    DefaultTimerD,
		auto100:   true,
		clientTxs: make(map[Key]ClientTx),
		serverTxs: make(map[Key]ServerTx),
	}
	for _, o := range opts {
		o(l)
	}
	return l
}

// Clock exposes the virtual clock driving the layer.
func (l *Layer) Clock() *Clock { return l.clock }

// ClientTransactions returns the number of live client transactions.
func (l *Layer) ClientTransactions() int { return len(l.clientTxs) }

// ServerTransactions returns the number of live server transactions.
func (l *Layer) ServerTransactions() int { return len(l.serverTxs) }

func (l *Layer) send(tx Tx, m *Message) {
	if err := l.transport.Send(m); err != nil && l.handler != nil {
		l.handler.HandleTransportError(tx, err)
	}
}

// Receive routes an incoming message to the matching transaction.
//
// Responses are matched against client transactions. Requests are
// matched against server transactions; an unmatched request (other than
// ACK) creates a new server transaction. An ACK only ever matches an
// INVITE server transaction in the Completed state (i.e. the ACK to a
// non-2xx final response); any other ACK is handed to the TU without a
// transaction, since the ACK to a 2xx is end-to-end.
func (l *Layer) Receive(m *Message) error {
	key, err := keyFromMessage(m)
	if err != nil {
		return err
	}
	if !m.IsRequest {
		tx, ok := l.clientTxs[key]
		if !ok {
			return ErrNoTransaction
		}
		tx.receiveResponse(m)
		return nil
	}
	if strings.ToUpper(m.Method) == MethodAck {
		if tx, ok := l.serverTxs[key]; ok {
			if itx, ok := tx.(*InviteServerTx); ok && itx.state == StateCompleted {
				itx.receiveAck(m)
				return nil
			}
		}
		if l.handler != nil {
			l.handler.HandleRequest(nil, m)
		}
		return nil
	}
	if tx, ok := l.serverTxs[key]; ok {
		tx.receiveRequest(m)
		return nil
	}
	return l.newServerTx(key, m)
}

func (l *Layer) newServerTx(key Key, m *Message) error {
	if key.Method == MethodInvite {
		tx := newInviteServerTx(l, key, m)
		l.serverTxs[key] = tx
		tx.start()
		return nil
	}
	tx := newNonInviteServerTx(l, key, m)
	l.serverTxs[key] = tx
	tx.start()
	return nil
}

// NewInviteClientTx creates an INVITE client transaction for req and
// immediately sends the request, arming Timer A (unreliable only) and
// Timer B.
func (l *Layer) NewInviteClientTx(req *Message) (*InviteClientTx, error) {
	if !req.IsRequest || strings.ToUpper(req.Method) != MethodInvite {
		return nil, ErrInvalidMethod
	}
	key, err := keyFromMessage(req)
	if err != nil {
		return nil, err
	}
	if _, ok := l.clientTxs[key]; ok {
		return nil, ErrDuplicateTx
	}
	tx := newInviteClientTx(l, key, req)
	l.clientTxs[key] = tx
	tx.start()
	return tx, nil
}

// NewNonInviteClientTx creates a non-INVITE client transaction for req
// and immediately sends the request, arming Timer E (unreliable only)
// and Timer F.
func (l *Layer) NewNonInviteClientTx(req *Message) (*NonInviteClientTx, error) {
	if !req.IsRequest {
		return nil, ErrInvalidMethod
	}
	switch strings.ToUpper(req.Method) {
	case MethodInvite, MethodAck:
		return nil, ErrInvalidMethod
	}
	key, err := keyFromMessage(req)
	if err != nil {
		return nil, err
	}
	if _, ok := l.clientTxs[key]; ok {
		return nil, ErrDuplicateTx
	}
	tx := newNonInviteClientTx(l, key, req)
	l.clientTxs[key] = tx
	tx.start()
	return tx, nil
}

// baseTx carries the state shared by all four transaction kinds.
type baseTx struct {
	l        *Layer
	key      Key
	state    State
	req      *Message
	reliable bool
}

func (b *baseTx) Key() Key          { return b.key }
func (b *baseTx) State() State      { return b.state }
func (b *baseTx) Reliable() bool    { return b.reliable }
func (b *baseTx) Request() *Message { return b.req }

func cancelTimers(ts ...*Timer) {
	for _, t := range ts {
		t.Cancel()
	}
}
