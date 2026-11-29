package jetstream

import (
	"context"
	"fmt"
	"sort"
	"sync"
	"time"
)

// AckPolicy selects how Consumer.Ack interprets an acknowledgement.
type AckPolicy uint8

const (
	// AckExplicit acknowledges exactly the supplied consumer sequence.
	AckExplicit AckPolicy = iota
	// AckAll acknowledges the supplied consumer sequence and every lower
	// unconsumed sequence.
	AckAll
	// AckNone acknowledges messages as soon as they are delivered.
	AckNone
)

// DeliverPolicy selects the consumer's initial stream cursor.
type DeliverPolicy uint8

const (
	// DeliverAll starts at the first retained message.
	DeliverAll DeliverPolicy = iota
	// DeliverLast starts at the last retained matching message.
	DeliverLast
	// DeliverLastPerSubject starts at the last retained message of every
	// matching concrete subject.
	DeliverLastPerSubject
	// DeliverByStartSequence starts at OptStartSeq.
	DeliverByStartSequence
	// DeliverByStartTime starts at the first message published at or after
	// OptStartTime.
	DeliverByStartTime
)

// ConsumerConfig configures a pull consumer.
//
// AckWait defaults to 30 seconds when zero. MaxAckPending and MaxDeliver use
// zero to mean unlimited. BackOff, when non-empty, takes precedence over
// AckWait for redelivery delays.
type ConsumerConfig struct {
	Name           string
	Durable        string
	FilterSubject  string
	DeliverPolicy  DeliverPolicy
	OptStartSeq    uint64
	OptStartTime   time.Time
	AckPolicy      AckPolicy
	AckWait        time.Duration
	MaxAckPending  int
	MaxDeliver     int
	BackOff        []time.Duration
	Ordered        bool
	AdvisoryBuffer int
}

// AdvisoryType identifies a consumer advisory event.
type AdvisoryType string

const (
	// AdvisoryMaxDeliveries is emitted when a message reaches MaxDeliver.
	AdvisoryMaxDeliveries AdvisoryType = "MAX_DELIVERIES"
	// AdvisoryTerminated is emitted for AckTerm.
	AdvisoryTerminated AdvisoryType = "ACK_TERM"
	// AdvisoryOrderedRebuilt is emitted when an ordered cursor self-heals.
	AdvisoryOrderedRebuilt AdvisoryType = "ORDERED_CONSUMER_REBUILT"
)

// Convenience aliases for consumers that prefer shorter advisory names.
const (
	MaxDeliveries          = AdvisoryMaxDeliveries
	AckTerminated          = AdvisoryTerminated
	OrderedConsumerRebuilt = AdvisoryOrderedRebuilt
)

// Advisory is an asynchronous consumer lifecycle event.
type Advisory struct {
	Type           AdvisoryType
	Stream         string
	Consumer       string
	StreamSequence uint64
	ConsumerSeq    uint64
	Deliveries     uint64
	Reason         string
	Time           time.Time
}

// Message is a delivery produced by a Consumer. The unexported consumer
// reference powers the NATS-style Ack/Nak/Term convenience methods.
type Message struct {
	Subject        string
	Data           []byte
	Header         map[string]string
	Timestamp      time.Time
	StreamName     string
	StreamSequence uint64
	ConsumerSeq    uint64
	NumDelivered   uint64

	consumer *Consumer
}

// Ack acknowledges this delivery. With AckAll policy it also acknowledges all
// lower consumer sequences.
func (m *Message) Ack() error {
	if m == nil || m.consumer == nil {
		return ErrAckNotFound
	}
	return m.consumer.Ack(m.ConsumerSeq)
}

// AckUpTo explicitly acknowledges every in-flight message up to this delivery,
// regardless of the configured AckPolicy.
func (m *Message) AckUpTo() error {
	if m == nil || m.consumer == nil {
		return ErrAckNotFound
	}
	return m.consumer.AckUpTo(m.ConsumerSeq)
}

// Nak schedules a default redelivery. If BackOff is configured its delay for
// the current attempt is used; otherwise redelivery is immediate.
func (m *Message) Nak(delay ...time.Duration) error {
	if m == nil || m.consumer == nil {
		return ErrAckNotFound
	}
	if len(delay) > 0 {
		return m.consumer.NakWithDelay(m.ConsumerSeq, delay[0])
	}
	return m.consumer.Nak(m.ConsumerSeq)
}

// AckNak is an alias for Nak.
func (m *Message) AckNak(delay ...time.Duration) error { return m.Nak(delay...) }

// InProgress resets the AckWait timer without increasing NumDelivered.
func (m *Message) InProgress() error {
	if m == nil || m.consumer == nil {
		return ErrAckNotFound
	}
	return m.consumer.InProgress(m.ConsumerSeq)
}

// AckProgress is an alias for InProgress.
func (m *Message) AckProgress() error { return m.InProgress() }

// Term permanently terminates this delivery without redelivery.
func (m *Message) Term() error {
	if m == nil || m.consumer == nil {
		return ErrAckNotFound
	}
	return m.consumer.Term(m.ConsumerSeq)
}

// AckTerm is an alias for Term.
func (m *Message) AckTerm() error { return m.Term() }

// ConsumerInfo is a point-in-time view of consumer progress.
type ConsumerInfo struct {
	Stream                string
	Name                  string
	Ordered               bool
	NumPending            uint64
	NumAckPending         int
	NumRedelivered        int
	NumWaiting            int
	NextConsumerSeq       uint64
	LastDeliveredConsumer uint64
	LastDeliveredStream   uint64
	LastProcessedConsumer uint64
	LastProcessedStream   uint64
}

// PullRequest describes a pull operation. Batch defaults to one. MaxBytes
// limits the sum of encoded message sizes (at least one message is returned
// when one is available). Expires bounds how long Pull waits for the first
// available message. NoWait forces an immediate return.
type PullRequest struct {
	Batch    int
	MaxBytes int
	Expires  time.Duration
	NoWait   bool
}

type inflightEntry struct {
	ConsumerSeq uint64
	StreamSeq   uint64
	Delivered   uint64
	Deadline    time.Time
}

type retryEntry struct {
	Due         time.Time
	Order       uint64
	StreamSeq   uint64
	Delivered   uint64
	FromConsSeq uint64
}

// Consumer implements JetStream pull-consumer semantics. It is safe for
// concurrent use.
type Consumer struct {
	stream *Stream
	cfg    ConsumerConfig
	name   string

	mu                    sync.Mutex
	closed                bool
	nextConsumerSeq       uint64
	nextStreamSeq         uint64
	startQueue            []uint64
	startTimePending      bool
	minStartTime          time.Time
	lastDeliveredConsumer uint64
	lastDeliveredStream   uint64
	lastProcessedConsumer uint64
	lastProcessedStream   uint64
	resumeFloor           uint64
	inflight              map[uint64]*inflightEntry
	retries               []retryEntry
	retryOrder            uint64
	history               map[uint64]uint64
	wake                  chan struct{}
	advisories            chan Advisory
	waiting               int
}

// NewConsumer creates and registers a consumer. It inherits the stream's
// clock, making stream and consumer timeouts deterministic together.
func NewConsumer(stream *Stream, cfg ConsumerConfig) (*Consumer, error) {
	if stream == nil {
		return nil, fmt.Errorf("%w: nil stream", ErrInvalidConfig)
	}
	if cfg.FilterSubject != "" && !IsValidSubjectFilter(cfg.FilterSubject) {
		return nil, fmt.Errorf("%w: consumer filter %q", ErrInvalidSubject, cfg.FilterSubject)
	}
	if cfg.AckWait < 0 || cfg.MaxAckPending < 0 || cfg.MaxDeliver < 0 {
		return nil, fmt.Errorf("%w: negative consumer limits", ErrInvalidConfig)
	}
	for _, delay := range cfg.BackOff {
		if delay < 0 {
			return nil, fmt.Errorf("%w: negative backoff", ErrInvalidConfig)
		}
	}
	if cfg.AckWait == 0 {
		cfg.AckWait = 30 * time.Second
	}
	if cfg.AdvisoryBuffer <= 0 {
		cfg.AdvisoryBuffer = 32
	}
	cfg.BackOff = append([]time.Duration(nil), cfg.BackOff...)

	name := cfg.Name
	if name == "" {
		name = cfg.Durable
	}
	if name == "" {
		name = stream.allocateConsumerName()
	}
	cfg.Name = name

	consumer := &Consumer{
		stream:          stream,
		cfg:             cfg,
		name:            name,
		nextConsumerSeq: 1,
		inflight:        make(map[uint64]*inflightEntry),
		history:         make(map[uint64]uint64),
		wake:            make(chan struct{}, 1),
		advisories:      make(chan Advisory, cfg.AdvisoryBuffer),
	}
	if err := consumer.initializeCursor(); err != nil {
		return nil, err
	}
	if err := stream.registerConsumer(consumer); err != nil {
		return nil, err
	}
	return consumer, nil
}

// Name returns the immutable consumer name.
func (c *Consumer) Name() string { return c.name }

func (c *Consumer) matchesSubject(subject string) bool {
	return c.cfg.FilterSubject == "" || SubjectMatches(c.cfg.FilterSubject, subject)
}

// Config returns a copy of the consumer config.
func (c *Consumer) Config() ConsumerConfig {
	cfg := c.cfg
	cfg.BackOff = append([]time.Duration(nil), c.cfg.BackOff...)
	return cfg
}

// Advisories returns the advisory event channel. Consumers never block while
// publishing an advisory; a full channel drops the oldest event.
func (c *Consumer) Advisories() <-chan Advisory { return c.advisories }

// AdvisoryChan is an alias for Advisories.
func (c *Consumer) AdvisoryChan() <-chan Advisory { return c.advisories }

// Pull fetches up to Batch messages. If no message is currently available and
// Expires is non-zero, Pull waits for a publish, retry, or expiry. It returns
// as soon as at least one message can be delivered.
func (c *Consumer) Pull(req PullRequest) ([]*Message, error) {
	return c.fetch(context.Background(), req)
}

// Fetch is an alias for Pull that is cancelled by ctx while waiting.
func (c *Consumer) Fetch(ctx context.Context, req PullRequest) ([]*Message, error) {
	if ctx == nil {
		ctx = context.Background()
	}
	return c.fetch(ctx, req)
}

// PullNow fetches immediately and never waits.
func (c *Consumer) PullNow(req PullRequest) ([]*Message, error) {
	req.NoWait = true
	return c.fetch(context.Background(), req)
}

// Ack acknowledges seq according to the configured AckPolicy.
func (c *Consumer) Ack(seq uint64) error {
	c.mu.Lock()
	if c.closed {
		c.mu.Unlock()
		return ErrConsumerClosed
	}
	c.advanceLocked(c.stream.clock.Now())
	var seqs []uint64
	if c.cfg.AckPolicy == AckAll {
		var err error
		seqs, err = c.ackUpToLocked(seq, true)
		if err != nil {
			c.mu.Unlock()
			return err
		}
	} else {
		entry, ok := c.inflight[seq]
		if !ok {
			c.mu.Unlock()
			return ErrAckNotFound
		}
		c.completeEntryLocked(entry)
		seqs = []uint64{entry.StreamSeq}
	}
	c.signalLocked()
	c.mu.Unlock()
	c.stream.acknowledgeMany(seqs, c)
	return nil
}

// AckUpTo acknowledges seq and every lower in-flight consumer sequence,
// releasing all corresponding MaxAckPending slots. It is valid regardless of
// the configured AckPolicy.
func (c *Consumer) AckUpTo(seq uint64) error {
	c.mu.Lock()
	if c.closed {
		c.mu.Unlock()
		return ErrConsumerClosed
	}
	c.advanceLocked(c.stream.clock.Now())
	seqs, err := c.ackUpToLocked(seq, true)
	if err != nil {
		c.mu.Unlock()
		return err
	}
	c.signalLocked()
	c.mu.Unlock()
	c.stream.acknowledgeMany(seqs, c)
	return nil
}

// AckAll is an alias for AckUpTo.
func (c *Consumer) AckAll(seq uint64) error { return c.AckUpTo(seq) }

// AckSync is an alias for Ack.
func (c *Consumer) AckSync(seq uint64) error { return c.Ack(seq) }

// Nak schedules a redelivery using BackOff when configured, or immediately
// when no backoff is configured.
func (c *Consumer) Nak(seq uint64) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return ErrConsumerClosed
	}
	c.advanceLocked(c.stream.clock.Now())
	entry, ok := c.inflight[seq]
	if !ok {
		return ErrAckNotFound
	}
	delay := c.backoffFor(entry.Delivered)
	return c.nakLocked(entry, delay)
}

// NakWithDelay schedules a redelivery after exactly delay. A zero delay means
// immediate redelivery. The delay overrides BackOff.
func (c *Consumer) NakWithDelay(seq uint64, delay time.Duration) error {
	if delay < 0 {
		return c.Nak(seq)
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return ErrConsumerClosed
	}
	c.advanceLocked(c.stream.clock.Now())
	entry, ok := c.inflight[seq]
	if !ok {
		return ErrAckNotFound
	}
	return c.nakLocked(entry, delay)
}

// AckNak is the protocol-style alias for Nak. A negative delay selects the
// configured BackOff schedule.
func (c *Consumer) AckNak(seq uint64, delay time.Duration) error {
	if delay < 0 {
		return c.Nak(seq)
	}
	return c.NakWithDelay(seq, delay)
}

// InProgress resets the AckWait deadline without changing NumDelivered.
func (c *Consumer) InProgress(seq uint64) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return ErrConsumerClosed
	}
	now := c.stream.clock.Now()
	c.advanceLocked(now)
	entry, ok := c.inflight[seq]
	if !ok {
		return ErrAckNotFound
	}
	entry.Deadline = now.Add(c.waitBeforeRedelivery(entry.Delivered))
	return nil
}

// AckProgress is an alias for InProgress.
func (c *Consumer) AckProgress(seq uint64) error { return c.InProgress(seq) }

// Term terminates seq permanently, releases its credit, and emits an advisory.
func (c *Consumer) Term(seq uint64) error {
	c.mu.Lock()
	if c.closed {
		c.mu.Unlock()
		return ErrConsumerClosed
	}
	now := c.stream.clock.Now()
	c.advanceLocked(now)
	entry, ok := c.inflight[seq]
	if !ok {
		c.mu.Unlock()
		return ErrAckNotFound
	}
	c.completeEntryLocked(entry)
	c.emitLocked(Advisory{
		Type:           AdvisoryTerminated,
		Stream:         c.stream.cfg.Name,
		Consumer:       c.name,
		StreamSequence: entry.StreamSeq,
		ConsumerSeq:    entry.ConsumerSeq,
		Deliveries:     entry.Delivered,
		Reason:         "ack term",
		Time:           now,
	})
	c.signalLocked()
	c.mu.Unlock()
	c.stream.acknowledgeMany([]uint64{entry.StreamSeq}, c)
	return nil
}

// AckTerm is an alias for Term.
func (c *Consumer) AckTerm(seq uint64) error { return c.Term(seq) }

// Tick processes AckWait deadlines and promotes due retries. Pull also calls
// Tick internally. It is useful with a FakeClock when no pull is outstanding.
func (c *Consumer) Tick() {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return
	}
	c.advanceLocked(c.stream.clock.Now())
}

// Info returns a point-in-time progress snapshot.
func (c *Consumer) Info() ConsumerInfo {
	c.mu.Lock()
	defer c.mu.Unlock()
	if !c.closed {
		c.advanceLocked(c.stream.clock.Now())
	}
	pending := uint64(0)
	if !c.closed {
		pending = c.stream.pendingCount(c.nextStreamSeq, c.cfg.FilterSubject)
		if len(c.startQueue) > 0 {
			for _, seq := range c.startQueue {
				if _, err := c.stream.Get(seq); err == nil {
					pending++
				}
			}
		}
	}
	return ConsumerInfo{
		Stream:                c.stream.cfg.Name,
		Name:                  c.name,
		Ordered:               c.cfg.Ordered,
		NumPending:            pending,
		NumAckPending:         len(c.inflight),
		NumRedelivered:        len(c.retries),
		NumWaiting:            c.waiting,
		NextConsumerSeq:       c.nextConsumerSeq,
		LastDeliveredConsumer: c.lastDeliveredConsumer,
		LastDeliveredStream:   c.lastDeliveredStream,
		LastProcessedConsumer: c.lastProcessedConsumer,
		LastProcessedStream:   c.lastProcessedStream,
	}
}

// Mapping resolves a consumer sequence to its stream sequence, including
// sequences that have already been acknowledged or redelivered.
func (c *Consumer) Mapping(consumerSeq uint64) (uint64, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	seq, ok := c.history[consumerSeq]
	return seq, ok
}

// InFlight returns the current in-flight consumer sequences in ascending
// order.
func (c *Consumer) InFlight() []uint64 {
	c.mu.Lock()
	defer c.mu.Unlock()
	seqs := make([]uint64, 0, len(c.inflight))
	for seq := range c.inflight {
		seqs = append(seqs, seq)
	}
	sort.Slice(seqs, func(i, j int) bool { return seqs[i] < seqs[j] })
	return seqs
}

// RepairOrdered validates the ordered consumer gate and rebuilds the stream
// cursor from the last successfully completed stream sequence plus one when a
// sequence gap or stream truncation is detected. It returns true when a
// repair was performed. Pull invokes this automatically for ordered
// consumers.
func (c *Consumer) RepairOrdered() (bool, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return false, ErrConsumerClosed
	}
	if !c.cfg.Ordered {
		return false, nil
	}
	repairedSeq := c.repairConsumerSequenceLocked()
	repairedStream := c.repairOrderedCursorLocked(c.stream.clock.Now())
	return repairedSeq || repairedStream, nil
}

// CheckConsumerSequence is the integration point for delivery bridges that
// observe a consumer sequence before handing the message to the state machine.
// If the observed sequence skips ahead, an ordered consumer rebuilds its
// cursor from the last completed stream sequence and re-establishes a
// contiguous consumer sequence. Non-ordered consumers ignore the check.
func (c *Consumer) CheckConsumerSequence(observed uint64) (bool, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return false, ErrConsumerClosed
	}
	if !c.cfg.Ordered {
		return false, nil
	}
	expected := c.lastDeliveredConsumer + 1
	repaired := false
	if observed != expected || c.nextConsumerSeq != expected {
		c.nextConsumerSeq = expected
		c.nextStreamSeq = c.resumeFloor + 1
		if c.nextStreamSeq < 1 {
			c.nextStreamSeq = 1
		}
		c.startQueue = nil
		c.retries = nil
		c.emitLocked(Advisory{
			Type:        AdvisoryOrderedRebuilt,
			Stream:      c.stream.cfg.Name,
			Consumer:    c.name,
			ConsumerSeq: expected,
			Reason:      "consumer sequence gap",
			Time:        c.stream.clock.Now(),
		})
		repaired = true
	}
	repaired = c.repairOrderedCursorLocked(c.stream.clock.Now()) || repaired
	return repaired, nil
}

// Close unregisters and closes the consumer.
func (c *Consumer) Close() error {
	c.mu.Lock()
	if c.closed {
		c.mu.Unlock()
		return nil
	}
	c.closed = true
	c.inflight = make(map[uint64]*inflightEntry)
	c.retries = nil
	c.signalLocked()
	c.mu.Unlock()
	c.stream.unregisterConsumer(c)
	return nil
}

func (c *Consumer) initializeCursor() error {
	c.stream.mu.Lock()
	if c.stream.closed {
		c.stream.mu.Unlock()
		return ErrStreamClosed
	}
	messages, first, next := c.stream.streamSnapshotLocked()
	c.stream.mu.Unlock()

	filtered := make([]*StoredMessage, 0, len(messages))
	for _, msg := range messages {
		if c.cfg.FilterSubject == "" || SubjectMatches(c.cfg.FilterSubject, msg.Subject) {
			filtered = append(filtered, msg)
		}
	}

	c.mu.Lock()
	defer c.mu.Unlock()
	c.nextStreamSeq = first
	c.resumeFloor = 0

	switch c.cfg.DeliverPolicy {
	case DeliverAll:
		if len(filtered) > 0 {
			c.nextStreamSeq = filtered[0].Sequence
			c.resumeFloor = filtered[0].Sequence - 1
		} else {
			c.nextStreamSeq = next
			c.resumeFloor = next - 1
		}
	case DeliverLast:
		if len(filtered) > 0 {
			c.nextStreamSeq = filtered[len(filtered)-1].Sequence
			c.resumeFloor = c.nextStreamSeq - 1
		} else {
			c.nextStreamSeq = next
			c.resumeFloor = next - 1
		}
	case DeliverLastPerSubject:
		lastBySubject := make(map[string]uint64)
		for _, msg := range filtered {
			lastBySubject[msg.Subject] = msg.Sequence
		}
		seqs := make([]uint64, 0, len(lastBySubject))
		for _, seq := range lastBySubject {
			seqs = append(seqs, seq)
		}
		sort.Slice(seqs, func(i, j int) bool { return seqs[i] < seqs[j] })
		c.startQueue = seqs
		if len(seqs) > 0 {
			c.nextStreamSeq = seqs[len(seqs)-1] + 1
			c.resumeFloor = seqs[0] - 1
		} else {
			c.nextStreamSeq = next
			c.resumeFloor = next - 1
		}
	case DeliverByStartSequence:
		start := c.cfg.OptStartSeq
		if start < 1 {
			start = 1
		}
		if len(filtered) > 0 && start <= filtered[0].Sequence {
			c.nextStreamSeq = filtered[0].Sequence
			c.resumeFloor = c.nextStreamSeq - 1
			break
		}
		c.nextStreamSeq = start
		c.resumeFloor = start - 1
		for _, msg := range filtered {
			if msg.Sequence >= start {
				c.nextStreamSeq = msg.Sequence
				c.resumeFloor = msg.Sequence - 1
				break
			}
		}
	case DeliverByStartTime:
		c.minStartTime = c.cfg.OptStartTime
		c.startTimePending = !c.cfg.OptStartTime.IsZero()
		if !c.startTimePending {
			if len(filtered) > 0 {
				c.nextStreamSeq = filtered[0].Sequence
				c.resumeFloor = filtered[0].Sequence - 1
			} else {
				c.nextStreamSeq = next
				c.resumeFloor = next - 1
			}
			break
		}
		c.nextStreamSeq = next
		c.resumeFloor = next - 1
		for _, msg := range filtered {
			if !msg.Timestamp.Before(c.cfg.OptStartTime) {
				c.nextStreamSeq = msg.Sequence
				c.resumeFloor = msg.Sequence - 1
				break
			}
		}
	default:
		return fmt.Errorf("%w: unknown deliver policy", ErrInvalidConfig)
	}
	return nil
}

func (c *Consumer) fetch(ctx context.Context, req PullRequest) ([]*Message, error) {
	if req.Batch <= 0 {
		req.Batch = 1
	}
	var deadline time.Time
	if req.Expires > 0 && !req.NoWait {
		deadline = c.stream.clock.Now().Add(req.Expires)
	}
	for {
		c.mu.Lock()
		if c.closed {
			c.mu.Unlock()
			return nil, ErrConsumerClosed
		}
		messages, autoDelete := c.pullLocked(req)
		nextEvent := c.nextEventLocked(c.stream.clock.Now())
		c.mu.Unlock()
		if len(autoDelete) > 0 {
			c.stream.acknowledgeMany(autoDelete, c)
		}
		if len(messages) > 0 {
			return messages, nil
		}
		if deadline.IsZero() {
			return messages, nil
		}
		remaining := deadline.Sub(c.stream.clock.Now())
		if remaining <= 0 {
			return messages, nil
		}
		if nextEvent > 0 {
			remaining = minDuration(remaining, nextEvent)
		}
		timer := c.stream.clock.After(remaining)
		c.mu.Lock()
		c.waiting++
		c.mu.Unlock()
		select {
		case <-ctx.Done():
			c.mu.Lock()
			c.waiting--
			c.mu.Unlock()
			return nil, ctx.Err()
		case <-c.wake:
		case <-timer:
		}
		c.mu.Lock()
		c.waiting--
		c.mu.Unlock()
	}
}

func (c *Consumer) pullLocked(req PullRequest) ([]*Message, []uint64) {
	now := c.stream.clock.Now()
	c.advanceLocked(now)
	if c.cfg.Ordered {
		c.repairConsumerSequenceLocked()
		c.repairOrderedCursorLocked(now)
	}

	maxBytes := req.MaxBytes
	var messages []*Message
	var autoDelete []uint64
	bytes := 0
	canDeliver := func(size int) bool {
		if len(messages) >= req.Batch {
			return false
		}
		if maxBytes <= 0 || len(messages) == 0 {
			return true
		}
		return bytes+size <= maxBytes
	}
	appendMessage := func(msg *Message, size int) {
		messages = append(messages, msg)
		bytes += size
		if c.cfg.AckPolicy == AckNone && c.stream.cfg.Retention == WorkQueuePolicy {
			autoDelete = append(autoDelete, msg.StreamSequence)
		} else if c.cfg.AckPolicy == AckNone && c.stream.cfg.Retention == InterestPolicy {
			autoDelete = append(autoDelete, msg.StreamSequence)
		}
	}

	for len(messages) < req.Batch {
		if c.cfg.Ordered && len(c.inflight) > 0 {
			break
		}
		if c.cfg.MaxAckPending > 0 && len(c.inflight) >= c.cfg.MaxAckPending {
			break
		}

		c.sortRetriesLocked()
		deliveredRetry := false
		for len(c.retries) > 0 && !c.retries[0].Due.After(now) {
			retry := c.retries[0]
			msg, err := c.stream.Get(retry.StreamSeq)
			if err != nil {
				c.retries = c.retries[1:]
				if c.cfg.Ordered {
					c.repairOrderedCursorLocked(now)
				}
				continue
			}
			if !canDeliver(msg.Size()) {
				break
			}
			c.retries = c.retries[1:]
			delivery, ok := c.deliverLocked(msg, retry.Delivered+1, now)
			if !ok {
				break
			}
			appendMessage(delivery, msg.Size())
			deliveredRetry = true
			break
		}
		if deliveredRetry {
			continue
		}
		if len(c.retries) > 0 {
			if c.cfg.Ordered {
				break
			}
			// A delayed retry must not starve new unique deliveries.
		}

		msg, ok := c.nextNewLocked(now)
		if !ok {
			break
		}
		if !canDeliver(msg.Size()) {
			c.nextStreamSeq = msg.Sequence
			break
		}
		delivery, delivered := c.deliverLocked(msg, 1, now)
		if !delivered {
			break
		}
		appendMessage(delivery, msg.Size())
	}
	return messages, autoDelete
}

func (c *Consumer) nextNewLocked(now time.Time) (*StoredMessage, bool) {
	for len(c.startQueue) > 0 {
		seq := c.startQueue[0]
		c.startQueue = c.startQueue[1:]
		msg, err := c.stream.Get(seq)
		if err != nil {
			continue
		}
		if c.startTimePending && msg.Timestamp.Before(c.minStartTime) {
			continue
		}
		c.startTimePending = false
		return msg, true
	}
	for {
		from := c.nextStreamSeq
		if from < 1 {
			from = 1
		}
		seq, found := c.stream.firstAtOrAfter(from, c.cfg.FilterSubject)
		if !found {
			next := c.stream.NextSequence()
			if next > c.nextStreamSeq {
				c.nextStreamSeq = next
			}
			return nil, false
		}
		msg, err := c.stream.Get(seq)
		if err != nil {
			c.nextStreamSeq = seq + 1
			continue
		}
		if c.startTimePending && msg.Timestamp.Before(c.minStartTime) {
			c.nextStreamSeq = seq + 1
			continue
		}
		c.startTimePending = false
		c.nextStreamSeq = seq + 1
		return msg, true
	}
}

func (c *Consumer) deliverLocked(msg *StoredMessage, delivered uint64, now time.Time) (*Message, bool) {
	if c.cfg.MaxDeliver > 0 && delivered > uint64(c.cfg.MaxDeliver) {
		return nil, false
	}
	consumerSeq := c.nextConsumerSeq
	c.nextConsumerSeq++
	c.lastDeliveredConsumer = consumerSeq
	c.lastDeliveredStream = msg.Sequence
	c.history[consumerSeq] = msg.Sequence

	delivery := &Message{
		Subject:        msg.Subject,
		Data:           append([]byte(nil), msg.Data...),
		Timestamp:      msg.Timestamp,
		StreamName:     msg.StreamName,
		StreamSequence: msg.Sequence,
		ConsumerSeq:    consumerSeq,
		NumDelivered:   delivered,
		consumer:       c,
	}
	if msg.Header != nil {
		delivery.Header = make(map[string]string, len(msg.Header))
		for key, value := range msg.Header {
			delivery.Header[key] = value
		}
	}

	if c.cfg.AckPolicy == AckNone {
		c.markProcessedLocked(consumerSeq, msg.Sequence)
	} else {
		c.inflight[consumerSeq] = &inflightEntry{
			ConsumerSeq: consumerSeq,
			StreamSeq:   msg.Sequence,
			Delivered:   delivered,
			Deadline:    now.Add(c.waitBeforeRedelivery(delivered)),
		}
	}
	return delivery, true
}

func (c *Consumer) advanceLocked(now time.Time) {
	if len(c.inflight) == 0 {
		return
	}
	seqs := make([]uint64, 0, len(c.inflight))
	for seq := range c.inflight {
		seqs = append(seqs, seq)
	}
	sort.Slice(seqs, func(i, j int) bool { return seqs[i] < seqs[j] })
	for _, seq := range seqs {
		entry, ok := c.inflight[seq]
		if !ok || entry.Deadline.After(now) {
			continue
		}
		c.failEntryLocked(entry, 0, now)
	}
}

func (c *Consumer) failEntryLocked(entry *inflightEntry, delay time.Duration, now time.Time) {
	delete(c.inflight, entry.ConsumerSeq)
	if c.cfg.MaxDeliver > 0 && entry.Delivered >= uint64(c.cfg.MaxDeliver) {
		c.resumeFloor = maxUint64(c.resumeFloor, entry.StreamSeq)
		c.emitLocked(Advisory{
			Type:           AdvisoryMaxDeliveries,
			Stream:         c.stream.cfg.Name,
			Consumer:       c.name,
			StreamSequence: entry.StreamSeq,
			ConsumerSeq:    entry.ConsumerSeq,
			Deliveries:     entry.Delivered,
			Reason:         "max deliveries reached",
			Time:           now,
		})
		c.signalLocked()
		return
	}
	c.retryOrder++
	c.retries = append(c.retries, retryEntry{
		Due:         now.Add(delay),
		Order:       c.retryOrder,
		StreamSeq:   entry.StreamSeq,
		Delivered:   entry.Delivered,
		FromConsSeq: entry.ConsumerSeq,
	})
	c.signalLocked()
}

func (c *Consumer) nakLocked(entry *inflightEntry, delay time.Duration) error {
	delete(c.inflight, entry.ConsumerSeq)
	if c.cfg.MaxDeliver > 0 && entry.Delivered >= uint64(c.cfg.MaxDeliver) {
		c.resumeFloor = maxUint64(c.resumeFloor, entry.StreamSeq)
		c.emitLocked(Advisory{
			Type:           AdvisoryMaxDeliveries,
			Stream:         c.stream.cfg.Name,
			Consumer:       c.name,
			StreamSequence: entry.StreamSeq,
			ConsumerSeq:    entry.ConsumerSeq,
			Deliveries:     entry.Delivered,
			Reason:         "max deliveries reached",
			Time:           c.stream.clock.Now(),
		})
		c.signalLocked()
		return nil
	}
	c.retryOrder++
	c.retries = append(c.retries, retryEntry{
		Due:         c.stream.clock.Now().Add(delay),
		Order:       c.retryOrder,
		StreamSeq:   entry.StreamSeq,
		Delivered:   entry.Delivered,
		FromConsSeq: entry.ConsumerSeq,
	})
	c.signalLocked()
	return nil
}

func (c *Consumer) ackUpToLocked(seq uint64, requireEntry bool) ([]uint64, error) {
	var entries []*inflightEntry
	for current, entry := range c.inflight {
		if current <= seq {
			entries = append(entries, entry)
		}
	}
	var retries []retryEntry
	if len(c.retries) > 0 {
		remaining := c.retries[:0]
		for _, retry := range c.retries {
			if retry.FromConsSeq <= seq {
				retries = append(retries, retry)
			} else {
				remaining = append(remaining, retry)
			}
		}
		c.retries = remaining
	}
	if len(entries) == 0 && len(retries) == 0 {
		if requireEntry {
			return nil, ErrAckNotFound
		}
		return nil, nil
	}
	sort.Slice(entries, func(i, j int) bool {
		return entries[i].ConsumerSeq < entries[j].ConsumerSeq
	})
	seqs := make([]uint64, 0, len(entries))
	for _, entry := range entries {
		delete(c.inflight, entry.ConsumerSeq)
		c.markProcessedLocked(entry.ConsumerSeq, entry.StreamSeq)
		seqs = append(seqs, entry.StreamSeq)
	}
	for _, retry := range retries {
		c.markProcessedLocked(retry.FromConsSeq, retry.StreamSeq)
		seqs = append(seqs, retry.StreamSeq)
	}
	return seqs, nil
}

func (c *Consumer) completeEntryLocked(entry *inflightEntry) {
	delete(c.inflight, entry.ConsumerSeq)
	c.markProcessedLocked(entry.ConsumerSeq, entry.StreamSeq)
}

func (c *Consumer) markProcessedLocked(consumerSeq, streamSeq uint64) {
	c.lastProcessedConsumer = maxUint64(c.lastProcessedConsumer, consumerSeq)
	c.lastProcessedStream = maxUint64(c.lastProcessedStream, streamSeq)
	c.resumeFloor = maxUint64(c.resumeFloor, streamSeq)
}

func (c *Consumer) backoffFor(delivered uint64) time.Duration {
	if len(c.cfg.BackOff) == 0 {
		return 0
	}
	index := int(delivered) - 1
	if index < 0 {
		index = 0
	}
	if index >= len(c.cfg.BackOff) {
		index = len(c.cfg.BackOff) - 1
	}
	return c.cfg.BackOff[index]
}

// waitBeforeRedelivery is the AckWait deadline for an attempt. BackOff
// replaces AckWait on a per-attempt basis, so the first delivery uses
// BackOff[0], the second BackOff[1], and so on.
func (c *Consumer) waitBeforeRedelivery(delivered uint64) time.Duration {
	if len(c.cfg.BackOff) > 0 {
		return c.backoffFor(delivered)
	}
	return c.cfg.AckWait
}

func (c *Consumer) repairConsumerSequenceLocked() bool {
	if !c.cfg.Ordered {
		return false
	}
	expected := c.lastDeliveredConsumer + 1
	if c.nextConsumerSeq == expected {
		return false
	}
	c.nextConsumerSeq = expected
	c.emitLocked(Advisory{
		Type:        AdvisoryOrderedRebuilt,
		Stream:      c.stream.cfg.Name,
		Consumer:    c.name,
		ConsumerSeq: expected,
		Reason:      "consumer sequence gap",
		Time:        c.stream.clock.Now(),
	})
	return true
}

func (c *Consumer) repairOrderedCursorLocked(now time.Time) bool {
	if !c.cfg.Ordered || len(c.startQueue) > 0 {
		return false
	}
	state := c.stream.State()
	expected := c.nextStreamSeq
	floor := c.resumeFloor + 1
	if floor > expected {
		expected = floor
	}
	if state.Messages == 0 {
		if c.nextStreamSeq < state.NextSeq {
			c.nextStreamSeq = state.NextSeq
			return true
		}
		return false
	}
	if expected < state.FirstSeq {
		expected = state.FirstSeq
	}
	if expected != c.nextStreamSeq {
		c.nextStreamSeq = expected
		c.emitRepairLocked(expected, now, "stream truncated")
		return true
	}
	if _, err := c.stream.Get(expected); err == nil {
		return false
	}
	next, found := c.stream.firstAtOrAfter(expected, c.cfg.FilterSubject)
	if !found {
		next = c.stream.NextSequence()
		if expected > next {
			next = expected
		}
	}
	if next == c.nextStreamSeq {
		return false
	}
	c.nextStreamSeq = next
	c.emitRepairLocked(next, now, "stream sequence gap")
	return true
}

func (c *Consumer) emitRepairLocked(streamSeq uint64, now time.Time, reason string) {
	c.emitLocked(Advisory{
		Type:           AdvisoryOrderedRebuilt,
		Stream:         c.stream.cfg.Name,
		Consumer:       c.name,
		StreamSequence: streamSeq,
		ConsumerSeq:    c.nextConsumerSeq,
		Reason:         reason,
		Time:           now,
	})
}

func (c *Consumer) emitLocked(advisory Advisory) {
	select {
	case c.advisories <- advisory:
	default:
		select {
		case <-c.advisories:
		default:
		}
		select {
		case c.advisories <- advisory:
		default:
		}
	}
}

func (c *Consumer) sortRetriesLocked() {
	sort.SliceStable(c.retries, func(i, j int) bool {
		if c.retries[i].Due.Equal(c.retries[j].Due) {
			return c.retries[i].Order < c.retries[j].Order
		}
		return c.retries[i].Due.Before(c.retries[j].Due)
	})
}

func (c *Consumer) nextEventLocked(now time.Time) time.Duration {
	var next time.Time
	for _, entry := range c.inflight {
		if next.IsZero() || entry.Deadline.Before(next) {
			next = entry.Deadline
		}
	}
	for _, retry := range c.retries {
		if next.IsZero() || retry.Due.Before(next) {
			next = retry.Due
		}
	}
	if next.IsZero() {
		return 0
	}
	delay := next.Sub(now)
	if delay < 0 {
		return time.Nanosecond
	}
	return delay
}

func (c *Consumer) wakeup() {
	c.mu.Lock()
	c.signalLocked()
	c.mu.Unlock()
}

func (c *Consumer) signalLocked() {
	select {
	case c.wake <- struct{}{}:
	default:
	}
}

func (c *Consumer) closeFromStream() {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return
	}
	c.closed = true
	c.inflight = make(map[uint64]*inflightEntry)
	c.retries = nil
	c.signalLocked()
}

func maxUint64(a, b uint64) uint64 {
	if a > b {
		return a
	}
	return b
}
