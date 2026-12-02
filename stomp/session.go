package stomp

import (
	"errors"
	"fmt"
	"strconv"
	"strings"
	"sync"
)

// AckMode is the acknowledgement mode of a subscription.
type AckMode int

const (
	// AckAuto: the server considers messages acknowledged as soon as they are
	// delivered, so no unacknowledged backlog is kept.
	AckAuto AckMode = iota
	// AckClient: ACK/NACK operate cumulatively on every unacknowledged message
	// up to and including the named message within that subscription.
	AckClient
	// AckClientIndividual: ACK/NACK affect only the named message.
	AckClientIndividual
)

func parseAckMode(value string) (AckMode, error) {
	switch value {
	case "", "auto":
		return AckAuto, nil
	case "client":
		return AckClient, nil
	case "client-individual":
		return AckClientIndividual, nil
	default:
		return 0, fmt.Errorf("stomp: unsupported ack mode %q", value)
	}
}

// String returns the STOMP 1.2 header spelling of the mode.
func (m AckMode) String() string {
	switch m {
	case AckAuto:
		return "auto"
	case AckClient:
		return "client"
	case AckClientIndividual:
		return "client-individual"
	default:
		return "unknown"
	}
}

// Message is a server-to-client delivery handed to Session.Deliver.
type Message struct {
	SubscriptionID string
	MessageID      string
	Destination    string
	ContentType    string
	Body           []byte
	Extra          *Header
}

// SendFunc is invoked when a SEND settles. A transactional SEND fires during
// COMMIT; returning an error fails the whole commit atomically.
type SendFunc func(destination string, frame *Frame) error

// NackFunc is invoked when a NACK settles, receiving the affected messages in
// delivery order. Returning an error fails the settling frame or transaction.
type NackFunc func(subscriptionID string, messages []*UnackedMessage) error

// UnackedMessage describes one entry of a subscription backlog.
type UnackedMessage struct {
	AckID          string
	MessageID      string
	Destination    string
	SubscriptionID string
	Body           []byte
}

// Session coordinates protocol state for one STOMP 1.2 connection. Its methods
// are safe for concurrent use.
type Session struct {
	mu sync.Mutex

	OnSend SendFunc
	OnNack NackFunc

	connected     bool
	closed        bool
	nextAckID     uint64
	subscriptions map[string]*subscription
	transactions  map[string]*transaction
}

type subscription struct {
	id      string
	dest    string
	ackMode AckMode
	// Backlog in delivery order; auto-mode subscriptions keep it empty.
	backlog []*backlogEntry
}

type backlogEntry struct {
	ackID          string
	messageID      string
	destination    string
	subscriptionID string
	body           []byte
}

func (u *backlogEntry) public() *UnackedMessage {
	return &UnackedMessage{
		AckID:          u.ackID,
		MessageID:      u.messageID,
		Destination:    u.destination,
		SubscriptionID: u.subscriptionID,
		Body:           append([]byte(nil), u.body...),
	}
}

type txnActionKind int

const (
	txnSend txnActionKind = iota
	txnAck
	txnNack
)

type txnAction struct {
	kind        txnActionKind
	frame       *Frame
	destination string
	ackID       string
}

type transaction struct {
	id      string
	actions []*txnAction
}

// NewSession creates an idle session with no-op handlers.
func NewSession() *Session {
	return &Session{
		OnSend:        func(string, *Frame) error { return nil },
		OnNack:        func(string, []*UnackedMessage) error { return nil },
		subscriptions: make(map[string]*subscription),
		transactions:  make(map[string]*transaction),
	}
}

// Connected reports whether the CONNECT handshake completed and the session is
// still open.
func (s *Session) Connected() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.connected && !s.closed
}

// Closed reports whether the session ended through DISCONNECT, Close or a fatal
// protocol error.
func (s *Session) Closed() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.closed
}

// ActiveTransactions returns the IDs of currently open transactions.
func (s *Session) ActiveTransactions() []string {
	s.mu.Lock()
	defer s.mu.Unlock()
	ids := make([]string, 0, len(s.transactions))
	for id := range s.transactions {
		ids = append(ids, id)
	}
	return ids
}

// UnackedCount returns the current backlog size of a subscription.
func (s *Session) UnackedCount(subscriptionID string) int {
	s.mu.Lock()
	defer s.mu.Unlock()
	sub, ok := s.subscriptions[subscriptionID]
	if !ok {
		return 0
	}
	return len(sub.backlog)
}

// Handle processes one decoded client frame and returns the frames to send
// back. A non-nil error is fatal: the accompanying ERROR frame must be written
// and the connection closed, because the session is marked closed.
func (s *Session) Handle(f *Frame) ([]*Frame, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	if f == nil {
		return nil, errors.New("stomp: cannot process nil frame")
	}
	if s.closed {
		return nil, errors.New("stomp: session is closed")
	}

	switch f.Command {
	case CmdConnect, CmdStomp:
		return s.handleConnect(f)
	case CmdDisconnect:
		if !s.connected {
			return s.fail("not connected")
		}
		s.closed = true
		// Pending transactions are discarded atomically on disconnect.
		s.transactions = make(map[string]*transaction)
		out := []*Frame{}
		if receiptID, ok := f.Header.Get(HeaderReceipt); ok {
			out = append(out, receiptFrame(receiptID))
		}
		return out, nil
	}

	if !s.connected {
		return s.fail("first frame must be CONNECT or STOMP")
	}

	switch f.Command {
	case CmdSend:
		return s.handleSend(f)
	case CmdSubscribe:
		return s.handleSubscribe(f)
	case CmdUnsubscribe:
		return s.handleUnsubscribe(f)
	case CmdAck, CmdNack:
		return s.handleAckNack(f)
	case CmdBegin:
		return s.handleBegin(f)
	case CmdCommit:
		return s.handleCommit(f)
	case CmdAbort:
		return s.handleAbort(f)
	default:
		return s.fail(fmt.Sprintf("unknown command %q", f.Command))
	}
}

func (s *Session) handleConnect(f *Frame) ([]*Frame, error) {
	if s.connected {
		return s.fail("connection already established")
	}
	if _, ok := f.Header.Get(HeaderHost); !ok {
		return s.fail("CONNECT frame must contain a host header")
	}

	// A missing accept-version indicates a STOMP 1.0 client.
	version := "1.2"
	if raw, ok := f.Header.Get(HeaderAcceptVersion); ok {
		supported := false
		for _, v := range splitCSV(raw) {
			if v == "1.2" {
				supported = true
				break
			}
		}
		if !supported {
			errFrame := errorFrame(
				"Supported version mismatch",
				"Supported protocol versions are: 1.2",
				nil,
			)
			if receiptID, ok := f.Header.Get(HeaderReceipt); ok {
				errFrame.Header.Set(HeaderReceiptID, receiptID)
			}
			s.closed = true
			return []*Frame{errFrame}, errors.New("stomp: client does not support STOMP 1.2")
		}
	} else {
		version = "1.0"
	}

	s.connected = true
	connected := &Frame{
		Command: CmdConnected,
		Header: NewHeader(
			HeaderVersion, version,
			HeaderHeartBeat, "0,0",
		),
	}
	return []*Frame{connected}, nil
}

func (s *Session) handleSend(f *Frame) ([]*Frame, error) {
	destination, ok := f.Header.Get(HeaderDestination)
	if !ok || destination == "" {
		return s.fail("SEND frame must contain a destination header")
	}
	if txnID, ok := f.Header.Get(HeaderTransaction); ok {
		txn, err := s.requireTxn(txnID)
		if err != nil {
			return s.failError(err)
		}
		txn.actions = append(txn.actions, &txnAction{
			kind:        txnSend,
			frame:       cloneFrame(f),
			destination: destination,
		})
		return nil, nil
	}
	if err := s.OnSend(destination, f); err != nil {
		return s.failError(err)
	}
	return s.receiptIfRequested(f), nil
}

func (s *Session) handleSubscribe(f *Frame) ([]*Frame, error) {
	id, ok := f.Header.Get(HeaderID)
	if !ok || id == "" {
		return s.fail("SUBSCRIBE frame must contain an id header")
	}
	destination, ok := f.Header.Get(HeaderDestination)
	if !ok || destination == "" {
		return s.fail("SUBSCRIBE frame must contain a destination header")
	}
	if _, exists := s.subscriptions[id]; exists {
		return s.fail(fmt.Sprintf("subscription %q already exists", id))
	}
	ackValue, _ := f.Header.Get(HeaderAck)
	mode, err := parseAckMode(ackValue)
	if err != nil {
		return s.failError(err)
	}
	s.subscriptions[id] = &subscription{id: id, dest: destination, ackMode: mode}
	return s.receiptIfRequested(f), nil
}

func (s *Session) handleUnsubscribe(f *Frame) ([]*Frame, error) {
	id, ok := f.Header.Get(HeaderID)
	if !ok || id == "" {
		return s.fail("UNSUBSCRIBE frame must contain an id header")
	}
	sub, ok := s.subscriptions[id]
	if !ok {
		return s.fail(fmt.Sprintf("subscription %q does not exist", id))
	}
	delete(s.subscriptions, id)
	sub.backlog = nil
	return s.receiptIfRequested(f), nil
}

func (s *Session) handleAckNack(f *Frame) ([]*Frame, error) {
	ackID, ok := f.Header.Get(HeaderID)
	if !ok || ackID == "" {
		return s.fail(f.Command + " frame must contain an id header")
	}
	kind := txnAck
	if f.Command == CmdNack {
		kind = txnNack
	}
	if txnID, ok := f.Header.Get(HeaderTransaction); ok {
		txn, err := s.requireTxn(txnID)
		if err != nil {
			return s.failError(err)
		}
		txn.actions = append(txn.actions, &txnAction{
			kind:  kind,
			frame: cloneFrame(f),
			ackID: ackID,
		})
		return nil, nil
	}

	entry, sub, err := s.locateUnacked(ackID)
	if err != nil {
		return s.failError(err)
	}
	affected := s.affectedEntries(sub, entry)
	if kind == txnNack {
		if err := s.OnNack(sub.id, publicList(affected)); err != nil {
			return s.failError(err)
		}
	}
	s.removeByID(sub, idSet(affected))
	return s.receiptIfRequested(f), nil
}

func (s *Session) handleBegin(f *Frame) ([]*Frame, error) {
	id, ok := f.Header.Get(HeaderTransaction)
	if !ok || id == "" {
		return s.fail("BEGIN frame must contain a transaction header")
	}
	if _, exists := s.transactions[id]; exists {
		return s.fail(fmt.Sprintf("transaction %q already in progress", id))
	}
	s.transactions[id] = &transaction{id: id}
	return s.receiptIfRequested(f), nil
}

// locateUnacked finds the backlog entry and its subscription. ACK ids are
// unique for the whole session and never reused.
func (s *Session) locateUnacked(ackID string) (*backlogEntry, *subscription, error) {
	for _, sub := range s.subscriptions {
		for _, entry := range sub.backlog {
			if entry.ackID == ackID {
				return entry, sub, nil
			}
		}
	}
	return nil, nil, fmt.Errorf("stomp: no unacknowledged message with id %q", ackID)
}

// affectedEntries applies the subscription mode: cumulative for client,
// single-entry for client-individual.
func (s *Session) affectedEntries(sub *subscription, target *backlogEntry) []*backlogEntry {
	if sub.ackMode == AckClientIndividual {
		return []*backlogEntry{target}
	}
	for i, entry := range sub.backlog {
		if entry == target {
			out := make([]*backlogEntry, i+1)
			copy(out, sub.backlog[:i+1])
			return out
		}
	}
	return []*backlogEntry{target}
}

func (s *Session) removeByID(sub *subscription, remove map[string]bool) {
	kept := sub.backlog[:0]
	for _, entry := range sub.backlog {
		if remove[entry.ackID] {
			continue
		}
		kept = append(kept, entry)
	}
	sub.backlog = kept
}

func (s *Session) requireTxn(id string) (*transaction, error) {
	txn, ok := s.transactions[id]
	if !ok {
		return nil, fmt.Errorf("stomp: transaction %q does not exist", id)
	}
	return txn, nil
}

func (s *Session) receiptIfRequested(f *Frame) []*Frame {
	if receiptID, ok := f.Header.Get(HeaderReceipt); ok {
		return []*Frame{receiptFrame(receiptID)}
	}
	return nil
}

// handleCommit settles a transaction in two phases. First every buffered
// action is validated and all handler callbacks run; only when they all
// succeed is the acknowledgement state mutated. Any failure therefore leaves
// the session and the open transaction completely untouched.
func (s *Session) handleCommit(f *Frame) ([]*Frame, error) {
	id, ok := f.Header.Get(HeaderTransaction)
	if !ok || id == "" {
		return s.fail("COMMIT frame must contain a transaction header")
	}
	txn, ok := s.transactions[id]
	if !ok {
		return s.fail(fmt.Sprintf("transaction %q does not exist", id))
	}

	type planned struct {
		action   *txnAction
		sub      *subscription
		affected []*backlogEntry
	}
	plan := make([]*planned, 0, len(txn.actions))

	// Phase 1a: validate structure and compute backlog effects. No mutation.
	for _, action := range txn.actions {
		p := &planned{action: action}
		switch action.kind {
		case txnSend:
			if action.destination == "" {
				return s.fail("buffered SEND has no destination")
			}
		case txnAck, txnNack:
			entry, sub, err := s.locateUnacked(action.ackID)
			if err != nil {
				return s.failError(err)
			}
			p.sub = sub
			p.affected = s.affectedEntries(sub, entry)
		}
		plan = append(plan, p)
	}

	// Phase 1b: run all side-effecting callbacks in buffering order.
	for _, p := range plan {
		switch p.action.kind {
		case txnSend:
			if err := s.OnSend(p.action.destination, p.action.frame); err != nil {
				return s.failTx(err)
			}
		case txnNack:
			if err := s.OnNack(p.sub.id, publicList(p.affected)); err != nil {
				return s.failTx(err)
			}
		}
	}

	// Phase 2: apply backlog removals once per subscription.
	removals := make(map[*subscription]map[string]bool)
	var receipts []string
	for _, p := range plan {
		if rid, ok := p.action.frame.Header.Get(HeaderReceipt); ok {
			receipts = append(receipts, rid)
		}
		if p.action.kind != txnAck && p.action.kind != txnNack {
			continue
		}
		set, ok := removals[p.sub]
		if !ok {
			set = make(map[string]bool)
			removals[p.sub] = set
		}
		for _, entry := range p.affected {
			set[entry.ackID] = true
		}
	}
	for sub, set := range removals {
		s.removeByID(sub, set)
	}

	delete(s.transactions, id)

	out := make([]*Frame, 0, len(receipts)+1)
	for _, rid := range receipts {
		out = append(out, receiptFrame(rid))
	}
	if receiptID, ok := f.Header.Get(HeaderReceipt); ok {
		out = append(out, receiptFrame(receiptID))
	}
	return out, nil
}

func (s *Session) handleAbort(f *Frame) ([]*Frame, error) {
	id, ok := f.Header.Get(HeaderTransaction)
	if !ok || id == "" {
		return s.fail("ABORT frame must contain a transaction header")
	}
	if _, ok := s.transactions[id]; !ok {
		return s.fail(fmt.Sprintf("transaction %q does not exist", id))
	}
	// Dropping the buffered actions rolls back every uncommitted effect:
	// SEND frames were never delivered and no ACK/NACK touched the backlog.
	delete(s.transactions, id)
	return s.receiptIfRequested(f), nil
}

// Deliver enqueues a MESSAGE frame for a subscription. Auto-mode messages are
// returned without entering a backlog; the other modes register a unique ack
// id so later ACK/NACK frames can reference them.
func (s *Session) Deliver(msg *Message) (*Frame, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	if s.closed {
		return nil, errors.New("stomp: session is closed")
	}
	if !s.connected {
		return nil, errors.New("stomp: cannot deliver before CONNECT")
	}
	sub, ok := s.subscriptions[msg.SubscriptionID]
	if !ok {
		return nil, fmt.Errorf("stomp: subscription %q does not exist", msg.SubscriptionID)
	}

	s.nextAckID++
	ackID := strconv.FormatUint(s.nextAckID, 10)

	header := NewHeader(
		HeaderDestination, msg.Destination,
		HeaderMessageID, msg.MessageID,
		HeaderSubscription, sub.id,
	)
	if sub.ackMode != AckAuto {
		header.Set(HeaderAck, ackID)
	}
	if msg.ContentType != "" {
		header.Set(HeaderContentType, msg.ContentType)
	}
	if msg.Extra != nil {
		for i := 0; i < msg.Extra.Len(); i++ {
			key, val := msg.Extra.At(i)
			if !header.Has(key) {
				header.Add(key, val)
			}
		}
	}

	frame := &Frame{Command: CmdMessage, Header: header, Body: msg.Body}
	if sub.ackMode != AckAuto {
		sub.backlog = append(sub.backlog, &backlogEntry{
			ackID:          ackID,
			messageID:      msg.MessageID,
			destination:    msg.Destination,
			subscriptionID: sub.id,
			body:           append([]byte(nil), msg.Body...),
		})
	}
	return frame, nil
}

// Close terminates the session and discards every open transaction, which
// atomically rolls back all uncommitted SEND/ACK/NACK actions.
func (s *Session) Close() {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.closed = true
	s.transactions = make(map[string]*transaction)
}

func (s *Session) fail(message string) ([]*Frame, error) {
	s.closed = true
	return []*Frame{errorFrame(message, message, nil)}, errors.New("stomp: " + message)
}

// failTx reports an error while keeping the session and the open transaction
// usable, so the client can retry or issue ABORT.
func (s *Session) failTx(err error) ([]*Frame, error) {
	message := err.Error()
	return []*Frame{errorFrame(message, message, nil)}, fmt.Errorf("stomp: %w", err)
}

// failError wraps a handler error with an ERROR frame while keeping the
// original error unwrappable via errors.Is.
func (s *Session) failError(err error) ([]*Frame, error) {
	s.closed = true
	message := err.Error()
	return []*Frame{errorFrame(message, message, nil)}, fmt.Errorf("stomp: %w", err)
}

func receiptFrame(receiptID string) *Frame {
	return &Frame{
		Command: CmdReceipt,
		Header:  NewHeader(HeaderReceiptID, receiptID),
	}
}

func errorFrame(shortMessage, detail string, body []byte) *Frame {
	if body == nil && detail != "" {
		body = []byte(detail)
	}
	return &Frame{
		Command: CmdError,
		Header: NewHeader(
			HeaderMessage, shortMessage,
		),
		Body: body,
	}
}

func cloneFrame(f *Frame) *Frame {
	clone := &Frame{Command: f.Command}
	if f.Header != nil {
		clone.Header = f.Header.Clone()
	}
	if f.Body != nil {
		clone.Body = append([]byte(nil), f.Body...)
	}
	return clone
}

func publicList(entries []*backlogEntry) []*UnackedMessage {
	out := make([]*UnackedMessage, len(entries))
	for i, entry := range entries {
		out[i] = entry.public()
	}
	return out
}

func idSet(entries []*backlogEntry) map[string]bool {
	set := make(map[string]bool, len(entries))
	for _, entry := range entries {
		set[entry.ackID] = true
	}
	return set
}

func splitCSV(raw string) []string {
	parts := strings.Split(raw, ",")
	out := make([]string, 0, len(parts))
	for _, part := range parts {
		out = append(out, strings.TrimSpace(part))
	}
	return out
}
