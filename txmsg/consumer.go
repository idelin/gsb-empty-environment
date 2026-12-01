package txmsg

import (
	"context"
	"fmt"
	"sync"
	"time"
)

// RetryPolicy configures the consumer NACK ladder.
type RetryPolicy struct {
	// DelayLadder is the wait before each redelivery. DelayLadder[i] is the
	// delay before the (i+2)-th delivery; the first retry after the initial
	// NACK uses DelayLadder[0]. The last element repeats for any further
	// retries.
	DelayLadder []time.Duration
	// MaxAttempts bounds delivery attempts including the first one. A
	// message whose NACK count reaches MaxAttempts is moved to the DLQ.
	// Defaults to len(DelayLadder) + 1.
	MaxAttempts int
}

func (r RetryPolicy) delayFor(attempt int) time.Duration {
	if len(r.DelayLadder) == 0 {
		return 0
	}
	idx := attempt - 1
	if idx < 0 {
		idx = 0
	}
	if idx >= len(r.DelayLadder) {
		idx = len(r.DelayLadder) - 1
	}
	return r.DelayLadder[idx]
}

func (r RetryPolicy) validate() error {
	if len(r.DelayLadder) == 0 {
		return fmt.Errorf("%w: retry delay ladder must not be empty", ErrInvalidConfig)
	}
	for i, d := range r.DelayLadder {
		if d < 0 {
			return fmt.Errorf("%w: delay ladder entry %d is negative", ErrInvalidConfig, i)
		}
	}
	if r.MaxAttempts <= 1 {
		return fmt.Errorf("%w: max attempts must be greater than one", ErrInvalidConfig)
	}
	return nil
}

// ConsumerConfig configures a Consumer.
type ConsumerConfig struct {
	// Store is the persistence layer; required.
	Store LogStore
	// Topic is the application topic consumed from; required.
	Topic string
	// Partitions is the number of partitions of Topic.
	Partitions int
	// Policy drives the NACK retry ladder and DLQ threshold; required.
	Policy RetryPolicy
	// Clock drives retry timing; defaults to RealClock.
	Clock Clock
	// SchedulerInterval is the tick granularity of the background loop.
	SchedulerInterval time.Duration
	// MaxPollRecords bounds how many records one Poll reads from a partition.
	MaxPollRecords int
}

// Delivery is one record handed to application code.
type Delivery struct {
	Topic     string
	Partition int
	Offset    int64
	Key       []byte
	Value     []byte
	Headers   []Header
	// Attempt counts this delivery, starting at one for the first hand-off.
	Attempt int
}

type pendingDelivery struct {
	delivery Delivery
	// inFlight is false while the item waits on the delay heap and true
	// while an application holds a Delivery for it.
	inFlight bool
}

func deliveryKey(topic string, partition int, offset int64) string {
	return fmt.Sprintf("%s#%d#%d", topic, partition, offset)
}

// Consumer reads one topic with per-partition offset commits, single-record
// NACK retry ladders and DLQ transfer.
type Consumer struct {
	cfg   ConsumerConfig
	clock Clock

	mu        sync.Mutex
	closed    bool
	scanPos   []int64
	committed []int64
	pending   map[string]*pendingDelivery
	heap      *delayQueue
	ready     []*pendingDelivery

	stopOnce  sync.Once
	startOnce sync.Once
	stopCh    chan struct{}
	doneCh    chan struct{}
	started   bool
}

// NewConsumer restores committed offsets from the store and returns a ready
// consumer. Internal DLQ and offset topics are created automatically.
func NewConsumer(cfg ConsumerConfig) (*Consumer, error) {
	if cfg.Store == nil {
		return nil, fmt.Errorf("%w: missing store", ErrInvalidConfig)
	}
	if cfg.Topic == "" || cfg.Topic == HalfTopic || cfg.Topic == StateTopic ||
		cfg.Topic == DLQTopic || cfg.Topic == OffsetTopic {
		return nil, fmt.Errorf("%w: consumer topic %q", ErrInvalidConfig, cfg.Topic)
	}
	if cfg.Partitions <= 0 {
		return nil, fmt.Errorf("%w: partition count must be positive", ErrInvalidConfig)
	}
	if cfg.Clock == nil {
		cfg.Clock = NewRealClock()
	}
	if cfg.SchedulerInterval <= 0 {
		cfg.SchedulerInterval = 20 * time.Millisecond
	}
	if cfg.MaxPollRecords <= 0 {
		cfg.MaxPollRecords = 100
	}
	if cfg.Policy.MaxAttempts == 0 {
		cfg.Policy.MaxAttempts = len(cfg.Policy.DelayLadder) + 1
	}
	if err := cfg.Policy.validate(); err != nil {
		return nil, err
	}
	for _, topic := range []string{DLQTopic, OffsetTopic} {
		if err := ensureInternalTopic(cfg.Store, topic); err != nil {
			return nil, err
		}
	}

	c := &Consumer{
		cfg:       cfg,
		clock:     cfg.Clock,
		scanPos:   make([]int64, cfg.Partitions),
		committed: make([]int64, cfg.Partitions),
		pending:   make(map[string]*pendingDelivery),
		heap:      newDelayQueue(),
		stopCh:    make(chan struct{}),
		doneCh:    make(chan struct{}),
	}
	if err := c.loadOffsets(); err != nil {
		return nil, err
	}
	copy(c.scanPos, c.committed)
	if err := c.rebuildPending(); err != nil {
		return nil, err
	}
	return c, nil
}

// rebuildPending replays every record after the committed watermark so that
// in-flight and retry-pending deliveries survive a process restart. Rebuilt
// entries start at attempt one again and are immediately pollable; the
// previously attempted count is not reconstructable from the topic itself,
// while offset and DLQ accounting remain exactly-once.
func (c *Consumer) rebuildPending() error {
	for partition := 0; partition < c.cfg.Partitions; partition++ {
		recs, err := readAllFrom(c.cfg.Store, c.cfg.Topic, partition, c.committed[partition])
		if err != nil {
			return err
		}
		for i, rec := range recs {
			offset := c.committed[partition] + int64(i)
			key := deliveryKey(c.cfg.Topic, partition, offset)
			pd := &pendingDelivery{
				delivery: Delivery{
					Topic:     c.cfg.Topic,
					Partition: partition,
					Offset:    offset,
					Key:       rec.Key,
					Value:     rec.Value,
					Headers:   rec.Headers,
					Attempt:   1,
				},
				inFlight: false,
			}
			c.pending[key] = pd
			c.ready = append(c.ready, pd)
			c.scanPos[partition] = offset + 1
		}
	}
	return nil
}

// loadOffsets replays the offset topic to recover the last committed offset
// of every partition. Events are keyed by partition.
func (c *Consumer) loadOffsets() error {
	recs, err := readAll(c.cfg.Store, OffsetTopic, 0)
	if err != nil {
		return fmt.Errorf("load offsets: %w", err)
	}
	for _, rec := range recs {
		partition, decodeErr := decodeInt64(rec.Key)
		if decodeErr != nil {
			return decodeErr
		}
		offset, decodeErr := decodeInt64(rec.Value)
		if decodeErr != nil {
			return decodeErr
		}
		if int(partition) < 0 || int(partition) >= len(c.committed) {
			return fmt.Errorf("%w: offset event for partition %d", ErrInvalidConfig, partition)
		}
		c.committed[partition] = offset
	}
	return nil
}

// persistOffset appends a commit marker for one partition. Callers must hold
// c.mu.
func (c *Consumer) persistOffset(partition int, offset int64) error {
	_, err := c.cfg.Store.Append(OffsetTopic, 0, []Record{{
		Key:   encodeInt64(int64(partition)),
		Value: encodeInt64(offset),
	}})
	return err
}

// Poll returns the next due Delivery, or nil when nothing is currently
// available. Retried records whose delay has elapsed are handed out before
// fresh topic records.
func (c *Consumer) Poll(ctx context.Context) (*Delivery, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return nil, ErrClosed
	}

	now := c.clock.Now().UnixNano()
	c.drainDue(now)
	if len(c.ready) > 0 {
		pd := c.ready[0]
		c.ready = c.ready[1:]
		pd.inFlight = true
		delivery := pd.delivery
		return &delivery, nil
	}

	for partition := 0; partition < c.cfg.Partitions; partition++ {
		batch, err := c.cfg.Store.Read(c.cfg.Topic, partition, c.scanPos[partition], c.cfg.MaxPollRecords)
		if err != nil {
			return nil, err
		}
		for _, rec := range batch.Records {
			offset := c.scanPos[partition]
			c.scanPos[partition] = offset + 1
			key := deliveryKey(c.cfg.Topic, partition, offset)
			if _, exists := c.pending[key]; exists {
				continue
			}
			pd := &pendingDelivery{
				delivery: Delivery{
					Topic:     c.cfg.Topic,
					Partition: partition,
					Offset:    offset,
					Key:       rec.Key,
					Value:     rec.Value,
					Headers:   rec.Headers,
					Attempt:   1,
				},
				inFlight: true,
			}
			c.pending[key] = pd
			c.ready = append(c.ready, pd)
			next := c.ready[0]
			c.ready = c.ready[1:]
			next.inFlight = true
			delivery := next.delivery
			return &delivery, nil
		}
	}
	return nil, nil
}

// drainDue moves heap entries whose deadline elapsed into the ready queue.
// Callers must hold c.mu.
func (c *Consumer) drainDue(nowUnixNano int64) {
	c.ready = append(c.ready, c.heap.popDue(nowUnixNano)...)
}

// Ack commits the delivery's partition offset when every earlier record of
// that partition is already acknowledged, then removes the pending entry.
func (c *Consumer) Ack(ctx context.Context, d *Delivery) error {
	if d == nil {
		return fmt.Errorf("%w: nil delivery", ErrInvalidMessage)
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return ErrClosed
	}
	key := deliveryKey(d.Topic, d.Partition, d.Offset)
	pd, ok := c.pending[key]
	if !ok || !pd.inFlight {
		return fmt.Errorf("%w: %s", ErrNotInFlight, key)
	}
	delete(c.pending, key)
	return c.advanceOffset(d.Partition)
}

// advanceOffset persists the highest contiguous committed offset for a
// partition. Callers must hold c.mu.
func (c *Consumer) advanceOffset(partition int) error {
	for {
		next := c.committed[partition]
		if next >= c.scanPos[partition] {
			return nil
		}
		key := deliveryKey(c.cfg.Topic, partition, next)
		if _, ok := c.pending[key]; ok {
			return nil
		}
		c.committed[partition] = next + 1
		if err := c.persistOffset(partition, next+1); err != nil {
			c.committed[partition] = next
			return err
		}
	}
}

// Nack negatively acknowledges a single delivery. Until MaxAttempts is
// reached the record is scheduled for redelivery after the configured ladder
// delay; the final failure atomically moves it to the DLQ with full
// provenance metadata and releases its offset watermark.
func (c *Consumer) Nack(ctx context.Context, d *Delivery, reason string) error {
	if d == nil {
		return fmt.Errorf("%w: nil delivery", ErrInvalidMessage)
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return ErrClosed
	}
	key := deliveryKey(d.Topic, d.Partition, d.Offset)
	pd, ok := c.pending[key]
	if !ok || !pd.inFlight {
		return fmt.Errorf("%w: %s", ErrNotInFlight, key)
	}

	if d.Attempt >= c.cfg.Policy.MaxAttempts {
		dlqRecord := dlqToRecord(DLQMessage{
			OriginalTopic:     d.Topic,
			OriginalPartition: d.Partition,
			OriginalOffset:    d.Offset,
			Attempts:          d.Attempt,
			Reason:            reason,
			Key:               d.Key,
			Value:             d.Value,
			Headers:           d.Headers,
		})
		if _, err := c.cfg.Store.Append(DLQTopic, 0, []Record{dlqRecord}); err != nil {
			return err
		}
		delete(c.pending, key)
		return c.advanceOffset(d.Partition)
	}

	pd.delivery.Attempt = d.Attempt + 1
	pd.inFlight = false
	delay := c.cfg.Policy.delayFor(d.Attempt)
	deadline := c.clock.Now().Add(delay).UnixNano()
	c.heap.push(pd, deadline)
	return nil
}

// RetryDue re-enqueues every redelivery whose ladder delay has elapsed. It
// is a no-op when nothing is due and is safe to call directly with a fake
// clock; Start runs it on the scheduler interval.
func (c *Consumer) RetryDue(ctx context.Context) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return ErrClosed
	}
	now := c.clock.Now().UnixNano()
	c.drainDue(now)
	return nil
}

// Start launches the background retry scheduler. Calling Start more than
// once has no effect.
func (c *Consumer) Start(ctx context.Context) {
	c.startOnce.Do(func() {
		c.mu.Lock()
		c.started = true
		c.mu.Unlock()
		go c.loop(ctx)
	})
}

func (c *Consumer) loop(ctx context.Context) {
	defer close(c.doneCh)
	for {
		select {
		case <-ctx.Done():
			return
		case <-c.stopCh:
			return
		case <-c.clock.After(c.cfg.SchedulerInterval):
			if err := c.RetryDue(ctx); err != nil {
				return
			}
		}
	}
}

// Close stops the background scheduler. Pending in-flight and delayed
// deliveries remain reconstructable from the topic and persisted offsets.
func (c *Consumer) Close() {
	c.stopOnce.Do(func() {
		c.mu.Lock()
		c.closed = true
		started := c.started
		c.mu.Unlock()
		close(c.stopCh)
		if started {
			<-c.doneCh
		}
	})
}

// CommittedOffset reports the persisted high-water mark of a partition.
func (c *Consumer) CommittedOffset(partition int) (int64, error) {
	if partition < 0 || partition >= c.cfg.Partitions {
		return 0, fmt.Errorf("%w: partition %d", ErrInvalidConfig, partition)
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.committed[partition], nil
}

// PendingCount reports deliveries currently in flight or waiting on the
// retry heap. It is primarily a test/observability helper.
func (c *Consumer) PendingCount() int {
	c.mu.Lock()
	defer c.mu.Unlock()
	return len(c.pending)
}
