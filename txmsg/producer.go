package txmsg

import (
	"context"
	"fmt"
	"sync"
	"time"
)

// TxState is the lifecycle state of a prepared transaction.
type TxState int

const (
	// TxPrepared is the half-message state: the message is durably stored on
	// the internal half topic and invisible to consumers.
	TxPrepared TxState = iota
	// TxCommitting means a terminal commit decision was persisted but the
	// target-topic delivery marker has not been confirmed yet.
	TxCommitting
	// TxCommitted means the message was atomically published to its target
	// partition exactly once.
	TxCommitted
	// TxRolledBack means a tombstone was written and the half message is
	// discarded forever.
	TxRolledBack
)

// String renders the state for logs and diagnostics.
func (s TxState) String() string {
	switch s {
	case TxPrepared:
		return "Prepared"
	case TxCommitting:
		return "Committing"
	case TxCommitted:
		return "Committed"
	case TxRolledBack:
		return "RolledBack"
	default:
		return fmt.Sprintf("TxState(%d)", int(s))
	}
}

// Message is an outbound transactional message.
type Message struct {
	Topic   string
	Key     []byte
	Value   []byte
	Headers []Header
}

// CheckDecision is the answer returned by a TransactionChecker.
type CheckDecision int

const (
	// CheckUnknown leaves the transaction prepared and schedules another
	// back-off check.
	CheckUnknown CheckDecision = iota
	// CheckCommit terminates the transaction by committing the half message.
	CheckCommit
	// CheckRollback terminates the transaction by rolling it back.
	CheckRollback
)

// TransactionChecker resolves the fate of a half-message whose terminal
// instruction did not arrive before checkTimeout. Implementations must be
// safe for concurrent use.
type TransactionChecker interface {
	Check(ctx context.Context, txID string, msg Message) (CheckDecision, error)
}

// TransactionCheckerFunc adapts a function to the TransactionChecker
// interface.
type TransactionCheckerFunc func(ctx context.Context, txID string, msg Message) (CheckDecision, error)

// Check implements TransactionChecker.
func (f TransactionCheckerFunc) Check(ctx context.Context, txID string, msg Message) (CheckDecision, error) {
	return f(ctx, txID, msg)
}

// ProducerConfig configures a transactional Producer.
type ProducerConfig struct {
	// Store is the persistence layer; required.
	Store LogStore
	// Checker is consulted on timeouts. Required when MaxCheckCount > 0.
	Checker TransactionChecker
	// IDs generates global transaction identifiers; defaults to UUIDv4.
	IDs IDGenerator
	// Clock drives timeout and back-off timing; defaults to RealClock.
	Clock Clock

	// CheckTimeout is how long a prepared transaction waits for an explicit
	// terminal instruction before the first check runs.
	CheckTimeout time.Duration
	// MaxCheckCount bounds checker invocations; after that many checks the
	// transaction is rolled back automatically.
	MaxCheckCount int
	// CheckBackoff is the base delay between checks; the n-th back-off is
	// CheckBackoff * 2^n, capped at MaxCheckBackoff.
	CheckBackoff time.Duration
	// MaxCheckBackoff caps exponential back-off; zero means no cap.
	MaxCheckBackoff time.Duration
	// SchedulerInterval is the tick granularity of the background loop.
	SchedulerInterval time.Duration
}

type txEntry struct {
	txID       string
	msg        Message
	state      TxState
	halfOffset int64
	checks     int
	nextCheck  time.Time
	// commitLogged marks the durable commit event as present, so a retried
	// commit does not append it twice.
	commitLogged bool
}

// Producer implements the half-message transaction state machine on top of a
// LogStore. All terminal transitions are serialized per producer and made
// durable before any externally visible effect.
type Producer struct {
	cfg   ProducerConfig
	clock Clock

	mu      sync.Mutex
	entries map[string]*txEntry
	closed  bool
	// commitMu serializes the durable commit protocol so concurrent Commit
	// calls cannot both publish the target record.
	commitMu sync.Mutex

	stopOnce  sync.Once
	startOnce sync.Once
	stopCh    chan struct{}
	doneCh    chan struct{}
	started   bool
}

// NewProducer restores any prepared or in-flight transactions from the store
// and returns a ready producer. Internal topics are created automatically.
func NewProducer(cfg ProducerConfig) (*Producer, error) {
	if cfg.Store == nil {
		return nil, fmt.Errorf("%w: missing store", ErrInvalidConfig)
	}
	if cfg.IDs == nil {
		cfg.IDs = NewUUIDv4Generator()
	}
	if cfg.Clock == nil {
		cfg.Clock = NewRealClock()
	}
	if cfg.CheckTimeout <= 0 {
		return nil, fmt.Errorf("%w: check timeout must be positive", ErrInvalidConfig)
	}
	if cfg.MaxCheckCount < 0 {
		return nil, fmt.Errorf("%w: max check count cannot be negative", ErrInvalidConfig)
	}
	if cfg.MaxCheckCount > 0 && cfg.Checker == nil {
		return nil, fmt.Errorf("%w: checker required when max check count > 0", ErrInvalidConfig)
	}
	if cfg.CheckBackoff <= 0 {
		cfg.CheckBackoff = time.Second
	}
	if cfg.SchedulerInterval <= 0 {
		cfg.SchedulerInterval = 20 * time.Millisecond
	}
	for _, topic := range []string{HalfTopic, StateTopic} {
		if err := ensureInternalTopic(cfg.Store, topic); err != nil {
			return nil, err
		}
	}

	p := &Producer{
		cfg:     cfg,
		clock:   cfg.Clock,
		entries: make(map[string]*txEntry),
		stopCh:  make(chan struct{}),
		doneCh:  make(chan struct{}),
	}
	if err := p.recover(); err != nil {
		return nil, err
	}
	return p, nil
}

func ensureInternalTopic(store LogStore, topic string) error {
	if ms, ok := store.(*MemoryStore); ok {
		return ms.EnsureTopic(topic, 1)
	}
	// Foreign stores manage their own schemas; a missing topic surfaces
	// through the regular read/append error path.
	return nil
}

func (p *Producer) recover() error {
	halves, err := readAll(p.cfg.Store, HalfTopic, 0)
	if err != nil {
		return fmt.Errorf("recover half log: %w", err)
	}
	entryByOffset := make(map[int64]*txEntry, len(halves))
	for offset, rec := range halves {
		msg, txID, ok := halfRecordToMessage(rec)
		if !ok {
			return fmt.Errorf("corrupt half record at offset %d", offset)
		}
		entry := &txEntry{
			txID:       txID,
			msg:        msg,
			state:      TxPrepared,
			halfOffset: int64(offset),
		}
		p.entries[txID] = entry
		entryByOffset[int64(offset)] = entry
	}

	events, err := readAll(p.cfg.Store, StateTopic, 0)
	if err != nil {
		return fmt.Errorf("recover state log: %w", err)
	}
	for _, rec := range events {
		env, err := decodeEnvelope(rec.Value)
		if err != nil {
			return err
		}
		var entry *txEntry
		switch env.kind {
		case stateCommit:
			halfOffset, decodeErr := decodeInt64(env.payload)
			if decodeErr != nil {
				return decodeErr
			}
			entry = entryByOffset[halfOffset]
		case stateRollback, stateDelivered:
			entry = p.entries[env.txID]
		default:
			return fmt.Errorf("unknown state event kind %d", env.kind)
		}
		if entry == nil {
			continue
		}
		switch env.kind {
		case stateCommit:
			entry.state = TxCommitting
			entry.commitLogged = true
		case stateRollback:
			entry.state = TxRolledBack
		case stateDelivered:
			entry.state = TxCommitted
			entry.commitLogged = true
		}
	}

	// Resume any interrupted commit before serving traffic. A commit event
	// without a matching delivered marker means the process crashed between
	// the two durable steps.
	for _, entry := range p.entries {
		if entry.state == TxCommitting {
			if err := p.runDeliver(entry); err != nil {
				return err
			}
		}
		if entry.state == TxPrepared {
			entry.nextCheck = p.clock.Now().Add(p.cfg.CheckTimeout)
		}
	}
	return nil
}

// SendHalf durably stores msg on the invisible half topic and returns the
// globally unique transaction identifier used for Commit and Rollback.
func (p *Producer) SendHalf(ctx context.Context, msg Message) (string, error) {
	if msg.Topic == "" || msg.Topic == HalfTopic || msg.Topic == StateTopic ||
		msg.Topic == DLQTopic || msg.Topic == OffsetTopic {
		return "", fmt.Errorf("%w: target topic %q", ErrInvalidMessage, msg.Topic)
	}
	txID, err := p.cfg.IDs.NewTxID()
	if err != nil {
		return "", err
	}

	p.mu.Lock()
	defer p.mu.Unlock()
	if p.closed {
		return "", ErrClosed
	}
	offset, err := p.cfg.Store.Append(HalfTopic, 0, []Record{messageToHalfRecord(msg, txID)})
	if err != nil {
		return "", err
	}
	p.entries[txID] = &txEntry{
		txID:       txID,
		msg:        msg,
		state:      TxPrepared,
		halfOffset: offset,
		nextCheck:  p.clock.Now().Add(p.cfg.CheckTimeout),
	}
	return txID, nil
}

// Commit atomically publishes the half message to its target partition.
// Repeated or racing commits for the same transaction are idempotent: the
// message is delivered at most once.
func (p *Producer) Commit(ctx context.Context, txID string) error {
	p.mu.Lock()
	if p.closed {
		p.mu.Unlock()
		return ErrClosed
	}
	entry, ok := p.entries[txID]
	if !ok {
		p.mu.Unlock()
		return fmt.Errorf("%w: %s", ErrUnknownTransaction, txID)
	}
	switch entry.state {
	case TxCommitted:
		p.mu.Unlock()
		return nil
	case TxCommitting:
		// A previous attempt persisted the decision but failed before the
		// delivery marker; resume the protocol.
		p.mu.Unlock()
		return p.runDeliver(entry)
	case TxRolledBack:
		p.mu.Unlock()
		return fmt.Errorf("%w: %s", ErrTransactionRolledBack, txID)
	}
	entry.state = TxCommitting
	p.mu.Unlock()

	return p.runDeliver(entry)
}

// runDeliver serializes delivery attempts and re-checks the entry state once
// the protocol lock is acquired, covering concurrent commits.
func (p *Producer) runDeliver(entry *txEntry) error {
	p.commitMu.Lock()
	defer p.commitMu.Unlock()

	p.mu.Lock()
	switch entry.state {
	case TxCommitted:
		p.mu.Unlock()
		return nil
	case TxRolledBack:
		p.mu.Unlock()
		return fmt.Errorf("%w: %s", ErrTransactionRolledBack, entry.txID)
	}
	p.mu.Unlock()
	return p.deliverCommit(entry)
}

// deliverCommit performs the durable commit protocol. The commit decision is
// persisted first; the target record and delivered marker then land in one
// atomic multi-partition append, so recovery never re-publishes.
func (p *Producer) deliverCommit(entry *txEntry) error {
	p.mu.Lock()
	needsCommitEvent := !entry.commitLogged
	p.mu.Unlock()

	if needsCommitEvent {
		if _, err := p.cfg.Store.Append(StateTopic, 0, []Record{{
			Key:   []byte(entry.txID),
			Value: encodeEnvelope(stateCommit, entry.txID, encodeInt64(entry.halfOffset)),
		}}); err != nil {
			p.mu.Lock()
			if !entry.commitLogged && entry.state == TxCommitting {
				entry.state = TxPrepared
			}
			p.mu.Unlock()
			return err
		}
		p.mu.Lock()
		entry.commitLogged = true
		p.mu.Unlock()
	}

	marker := Record{
		Key:   []byte(entry.txID),
		Value: encodeEnvelope(stateDelivered, entry.txID, nil),
	}
	if err := p.cfg.Store.AppendMulti([]AppendEntry{
		{Topic: entry.msg.Topic, Partition: 0, Records: []Record{halfEntryToTargetRecord(entry)}},
		{Topic: StateTopic, Partition: 0, Records: []Record{marker}},
	}); err != nil {
		return err
	}

	p.mu.Lock()
	entry.state = TxCommitted
	entry.commitLogged = true
	p.mu.Unlock()
	return nil
}

// Rollback writes a tombstone and discards the half message. Repeated or
// racing rollbacks are idempotent.
func (p *Producer) Rollback(ctx context.Context, txID string) error {
	p.mu.Lock()
	if p.closed {
		p.mu.Unlock()
		return ErrClosed
	}
	entry, ok := p.entries[txID]
	if !ok {
		p.mu.Unlock()
		return fmt.Errorf("%w: %s", ErrUnknownTransaction, txID)
	}
	switch entry.state {
	case TxRolledBack:
		p.mu.Unlock()
		return nil
	case TxCommitted, TxCommitting:
		p.mu.Unlock()
		return fmt.Errorf("%w: %s", ErrTransactionCommitted, txID)
	}
	if err := p.appendRollback(entry); err != nil {
		p.mu.Unlock()
		return err
	}
	entry.state = TxRolledBack
	p.mu.Unlock()
	return nil
}

// appendRollback persists the tombstone. Callers must hold p.mu; the store
// call itself is independent of the engine lock so storage implementations
// may take their own locks in any order.
func (p *Producer) appendRollback(entry *txEntry) error {
	if _, err := p.cfg.Store.Append(StateTopic, 0, []Record{{
		Key:   []byte(entry.txID),
		Value: encodeEnvelope(stateRollback, entry.txID, nil),
	}}); err != nil {
		return err
	}
	return nil
}

// RunChecks performs one scheduler pass: every prepared transaction whose
// check deadline has elapsed is inspected. Call it directly with a fake
// clock in tests, or use Start for the background loop.
func (p *Producer) RunChecks(ctx context.Context) error {
	now := p.clock.Now()

	p.mu.Lock()
	if p.closed {
		p.mu.Unlock()
		return ErrClosed
	}
	var due []*txEntry
	for _, entry := range p.entries {
		if entry.state == TxPrepared && !now.Before(entry.nextCheck) {
			due = append(due, entry)
		}
	}
	p.mu.Unlock()

	for _, entry := range due {
		if err := p.runCheck(ctx, entry); err != nil {
			return err
		}
	}
	return nil
}

func (p *Producer) runCheck(ctx context.Context, entry *txEntry) error {
	p.mu.Lock()
	if p.closed || entry.state != TxPrepared {
		p.mu.Unlock()
		return nil
	}
	if entry.checks >= p.cfg.MaxCheckCount {
		entry.checks++
		if err := p.appendRollback(entry); err != nil {
			p.mu.Unlock()
			return err
		}
		entry.state = TxRolledBack
		p.mu.Unlock()
		return nil
	}
	entry.checks++
	msg := entry.msg
	txID := entry.txID
	p.mu.Unlock()

	decision, err := p.cfg.Checker.Check(ctx, txID, msg)
	if err != nil {
		decision = CheckUnknown
	}

	p.mu.Lock()
	// A concurrent Commit or Rollback may have terminated the transaction
	// while the checker was running. Its durable decision wins.
	if entry.state != TxPrepared {
		p.mu.Unlock()
		return nil
	}
	switch decision {
	case CheckCommit:
		entry.state = TxCommitting
		p.mu.Unlock()
		return p.runDeliver(entry)
	case CheckRollback:
		err := p.appendRollback(entry)
		if err == nil {
			entry.state = TxRolledBack
		}
		p.mu.Unlock()
		return err
	default:
		entry.nextCheck = p.clock.Now().Add(p.checkBackoff(entry.checks))
		p.mu.Unlock()
		return nil
	}
}

// checkBackoff returns the delay after checkNumber checks: base * 2^(n-1),
// capped at MaxCheckBackoff when configured.
func (p *Producer) checkBackoff(checkNumber int) time.Duration {
	backoff := p.cfg.CheckBackoff
	for i := 1; i < checkNumber; i++ {
		backoff *= 2
		if p.cfg.MaxCheckBackoff > 0 && backoff >= p.cfg.MaxCheckBackoff {
			return p.cfg.MaxCheckBackoff
		}
	}
	if p.cfg.MaxCheckBackoff > 0 && backoff > p.cfg.MaxCheckBackoff {
		return p.cfg.MaxCheckBackoff
	}
	return backoff
}

// State reports the current lifecycle state of a transaction.
func (p *Producer) State(txID string) (TxState, error) {
	p.mu.Lock()
	defer p.mu.Unlock()
	entry, ok := p.entries[txID]
	if !ok {
		return 0, fmt.Errorf("%w: %s", ErrUnknownTransaction, txID)
	}
	return entry.state, nil
}

// CheckCount reports how many times the checker has been invoked for a
// transaction.
func (p *Producer) CheckCount(txID string) (int, error) {
	p.mu.Lock()
	defer p.mu.Unlock()
	entry, ok := p.entries[txID]
	if !ok {
		return 0, fmt.Errorf("%w: %s", ErrUnknownTransaction, txID)
	}
	return entry.checks, nil
}

// Start launches the background scheduler that periodically runs checks.
// Calling Start more than once has no effect.
func (p *Producer) Start(ctx context.Context) {
	p.startOnce.Do(func() {
		p.mu.Lock()
		p.started = true
		p.mu.Unlock()
		go p.loop(ctx)
	})
}

func (p *Producer) loop(ctx context.Context) {
	defer close(p.doneCh)
	for {
		select {
		case <-ctx.Done():
			return
		case <-p.stopCh:
			return
		case <-p.clock.After(p.cfg.SchedulerInterval):
			if err := p.RunChecks(ctx); err != nil {
				return
			}
		}
	}
}

// Close stops the background loop. It does not touch persisted data, so a
// later NewProducer over the same store resumes every transaction.
func (p *Producer) Close() {
	p.stopOnce.Do(func() {
		p.mu.Lock()
		p.closed = true
		started := p.started
		p.mu.Unlock()
		close(p.stopCh)
		if started {
			<-p.doneCh
		}
	})
}
