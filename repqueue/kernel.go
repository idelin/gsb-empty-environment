package repqueue

import (
	"fmt"
	"sort"
	"sync"
)

// Kernel is the embeddable broker-kernel facade. It owns the replicated log
// and the deterministic State machine and serializes all mutations with a
// mutex so a broker can call it from connection, consumer and ack goroutines.
//
// Leader-side mutation methods append a Command to the log (assigning the
// monotonic LogIndex) and immediately apply it to the local State. Followers
// use ApplyRemote with the leader's indexed commands. Recovery uses
// RestoreKernel with a canonical snapshot plus the incremental tail log.
type Kernel struct {
	mu    sync.Mutex
	cfg   Config
	log   *Log
	state *State

	// localSeq assigns leader-only auto message IDs when Enqueue is called
	// with an empty ID; the assigned ID travels inside the replicated command.
	localSeq uint64
}

// NewKernel creates an empty kernel with the given configuration.
func NewKernel(cfg Config) *Kernel {
	cfg = cfg.normalized()
	return &Kernel{
		cfg:   cfg,
		log:   newLog(),
		state: newState(cfg),
	}
}

// Config returns the kernel configuration.
func (k *Kernel) Config() Config {
	k.mu.Lock()
	defer k.mu.Unlock()
	return k.cfg
}

// AppliedIndex returns the last applied LogIndex.
func (k *Kernel) AppliedIndex() uint64 {
	k.mu.Lock()
	defer k.mu.Unlock()
	return k.state.appliedIndex
}

// Enqueue appends an Enqueue command and returns the stored message copy.
// An empty id is assigned by the leader as "msg-N".
func (k *Kernel) Enqueue(id string, body []byte, headers map[string]string) (*Message, error) {
	k.mu.Lock()
	defer k.mu.Unlock()

	if id == "" {
		for {
			k.localSeq++
			candidate := fmt.Sprintf("msg-%d", k.localSeq)
			if _, exists := k.state.messages[candidate]; !exists {
				id = candidate
				break
			}
		}
	}
	if _, exists := k.state.messages[id]; exists {
		return nil, fmt.Errorf("repqueue: duplicate message id %q", id)
	}
	command := k.log.Append(Command{
		Kind:      CmdEnqueue,
		MessageID: id,
		Body:      append(make([]byte, 0, len(body)), body...),
		Headers:   cloneHeaders(headers),
	})
	if _, err := k.state.Apply(command); err != nil {
		return nil, err
	}
	message := k.state.messages[id].clone()
	return &message, nil
}

// ConsumerUp appends a consumer-online command. Registration order determines
// SAC active election and RR rotation.
func (k *Kernel) ConsumerUp(id string) error {
	k.mu.Lock()
	defer k.mu.Unlock()

	if id == "" {
		return fmt.Errorf("repqueue: consumer id is required")
	}
	if _, exists := k.state.consumers[id]; exists {
		return ErrConsumerAlreadyRegistered
	}
	command := k.log.Append(Command{Kind: CmdConsumerUp, ConsumerID: id})
	_, err := k.state.Apply(command)
	return err
}

// ConsumerDown appends a consumer-offline command. Its atomic application
// unregisters the consumer, fails over all of its in-flight messages in
// original dispatch order (head requeue or DLQ) and elects the next SAC
// active consumer. This is the entry point for both disconnect and timeout
// detection (see HeartbeatMonitor).
func (k *Kernel) ConsumerDown(id string) (*FailoverResult, error) {
	k.mu.Lock()
	defer k.mu.Unlock()

	if _, ok := k.state.consumers[id]; !ok {
		return nil, fmt.Errorf("%w: %q", ErrUnknownConsumer, id)
	}
	command := k.log.Append(Command{Kind: CmdConsumerDown, ConsumerID: id})
	result, err := k.state.Apply(command)
	if err != nil {
		return nil, err
	}
	return cloneFailoverResult(result.Failover), nil
}

// Checkout is an explicit consumer pull/dispatch request. In SAC mode a
// non-active (standby) consumer receives an empty batch; in RoundRobin mode
// any registered consumer may pull from the head. max <= 0 means all queued.
func (k *Kernel) Checkout(consumerID string, max int) (*CheckoutResult, error) {
	k.mu.Lock()
	defer k.mu.Unlock()

	if _, ok := k.state.consumers[consumerID]; !ok {
		return nil, fmt.Errorf("%w: %q", ErrUnknownConsumer, consumerID)
	}
	command := k.log.Append(Command{
		Kind:       CmdCheckout,
		ConsumerID: consumerID,
		Max:        max,
	})
	result, err := k.state.Apply(command)
	if err != nil {
		return nil, err
	}
	return cloneCheckoutResult(result.Checkout), nil
}

// Dispatch is scheduler-driven dispatch: the state machine chooses the
// recipient deterministically (SAC active, or next RoundRobin consumer).
// max <= 0 means all queued messages.
func (k *Kernel) Dispatch(max int) (*CheckoutResult, error) {
	k.mu.Lock()
	defer k.mu.Unlock()

	command := k.log.Append(Command{Kind: CmdCheckout, Max: max})
	result, err := k.state.Apply(command)
	if err != nil {
		return nil, err
	}
	return cloneCheckoutResult(result.Checkout), nil
}

// Failover performs the seamless SAC switch in one locked, ordered step: it
// appends ConsumerDown (unregister + ordered failover) and then a Checkout to
// the next active consumer with the same batch bound. Because the down command
// is applied first, the new consumer can never receive messages before the old
// one is unregistered. The returned checkout is nil when no standby exists.
func (k *Kernel) Failover(consumerID string, max int) (*FailoverResult, *CheckoutResult, error) {
	k.mu.Lock()
	defer k.mu.Unlock()

	if _, ok := k.state.consumers[consumerID]; !ok {
		return nil, nil, fmt.Errorf("%w: %q", ErrUnknownConsumer, consumerID)
	}
	down := k.log.Append(Command{Kind: CmdConsumerDown, ConsumerID: consumerID})
	downResult, err := k.state.Apply(down)
	if err != nil {
		return nil, nil, err
	}
	failover := cloneFailoverResult(downResult.Failover)

	var checkout *CheckoutResult
	next := failover.NextActive
	if next != "" {
		checkoutCmd := k.log.Append(Command{
			Kind:       CmdCheckout,
			ConsumerID: next,
			Max:        max,
		})
		checkoutResult, err := k.state.Apply(checkoutCmd)
		if err != nil {
			return failover, nil, err
		}
		checkout = cloneCheckoutResult(checkoutResult.Checkout)
	}
	return failover, checkout, nil
}

// Ack settles one in-flight message. The message is removed from the delivery
// table and forgotten; its log entries remain until compaction.
func (k *Kernel) Ack(consumerID, messageID string) error {
	return k.AckMany(consumerID, []string{messageID})
}

// Settle is the broker-kernel alias for Ack.
func (k *Kernel) Settle(consumerID, messageID string) error {
	return k.Ack(consumerID, messageID)
}

// AckMany settles a batch of messages, which may be acknowledged out of order.
func (k *Kernel) AckMany(consumerID string, messageIDs []string) error {
	k.mu.Lock()
	defer k.mu.Unlock()

	if _, ok := k.state.consumers[consumerID]; !ok {
		return fmt.Errorf("%w: %q", ErrUnknownConsumer, consumerID)
	}
	for _, messageID := range messageIDs {
		delivery, ok := k.state.inflight[messageID]
		if !ok {
			return fmt.Errorf("%w: %q", ErrNotInFlight, messageID)
		}
		if delivery.ConsumerID != consumerID {
			return fmt.Errorf("%w: message %q held by %q", ErrConsumerMismatch, messageID, delivery.ConsumerID)
		}
	}
	command := k.log.Append(Command{
		Kind:       CmdAck,
		ConsumerID: consumerID,
		MessageIDs: cloneStrings(messageIDs),
	})
	_, err := k.state.Apply(command)
	return err
}

// Return returns in-flight messages to the queue head in original dispatch
// order, applying the DeliveryLimit dead-letter policy.
func (k *Kernel) Return(consumerID string, messageIDs []string) (*ReturnResult, error) {
	return k.applyReturn(consumerID, messageIDs, true, "return")
}

// Nack returns or rejects in-flight messages. When requeue is true it behaves
// like Return; when false the messages are routed directly to the DLQ.
func (k *Kernel) Nack(consumerID string, messageIDs []string, requeue bool) (*ReturnResult, error) {
	reason := "nack"
	if requeue {
		reason = "return"
	}
	return k.applyReturn(consumerID, messageIDs, requeue, reason)
}

func (k *Kernel) applyReturn(consumerID string, messageIDs []string, requeue bool, reason string) (*ReturnResult, error) {
	k.mu.Lock()
	defer k.mu.Unlock()

	if _, ok := k.state.consumers[consumerID]; !ok {
		return nil, fmt.Errorf("%w: %q", ErrUnknownConsumer, consumerID)
	}
	if len(messageIDs) > 0 {
		for _, messageID := range messageIDs {
			delivery, ok := k.state.inflight[messageID]
			if !ok {
				return nil, fmt.Errorf("%w: %q", ErrNotInFlight, messageID)
			}
			if delivery.ConsumerID != consumerID {
				return nil, fmt.Errorf("%w: message %q held by %q", ErrConsumerMismatch, messageID, delivery.ConsumerID)
			}
		}
	}
	command := k.log.Append(Command{
		Kind:       CmdReturn,
		ConsumerID: consumerID,
		MessageIDs: cloneStrings(messageIDs),
		Requeue:    requeue,
		Reason:     reason,
	})
	result, err := k.state.Apply(command)
	if err != nil {
		return nil, err
	}
	return cloneReturnResult(result.Return), nil
}

// ApplyRemote applies a command replicated from a leader (or loaded from a
// tail log) to this replica's state and appends it to the local log.
func (k *Kernel) ApplyRemote(command Command) (*ApplyResult, error) {
	k.mu.Lock()
	defer k.mu.Unlock()

	if command.Index <= k.state.appliedIndex {
		return nil, fmt.Errorf("repqueue: stale command index %d (applied %d)", command.Index, k.state.appliedIndex)
	}
	k.log.AppendEntry(command)
	return k.state.Apply(command)
}

// Snapshot builds a deterministic snapshot of the current state.
func (k *Kernel) Snapshot() *Snapshot {
	k.mu.Lock()
	defer k.mu.Unlock()
	return k.state.Snapshot()
}

// SnapshotBytes returns the canonical compact binary snapshot. Repeated calls
// on the same state return identical bytes.
func (k *Kernel) SnapshotBytes() ([]byte, error) {
	return EncodeSnapshot(k.Snapshot())
}

// Compact takes a snapshot at the current applied index and truncates the log
// prefix through that index. The returned bytes are the durable snapshot that
// pairs with the retained tail (Commands()) for recovery.
func (k *Kernel) Compact() ([]byte, error) {
	k.mu.Lock()
	defer k.mu.Unlock()

	data, err := EncodeSnapshot(k.state.Snapshot())
	if err != nil {
		return nil, err
	}
	k.log.TruncateThrough(k.state.appliedIndex)
	return data, nil
}

// Watermark returns the lowest-unacked safe truncation watermark.
func (k *Kernel) Watermark() uint64 {
	k.mu.Lock()
	defer k.mu.Unlock()
	return k.state.LowestUnackedIndex()
}

// TruncateToWatermark reclaims log entries with Index < Watermark(), i.e. the
// settled prefix strictly below the oldest unresolved occupied offset. It
// returns the new log base index.
func (k *Kernel) TruncateToWatermark() uint64 {
	k.mu.Lock()
	defer k.mu.Unlock()
	return k.log.TruncateBefore(k.state.LowestUnackedIndex())
}

// TruncateThrough removes log entries with Index <= through.
func (k *Kernel) TruncateThrough(through uint64) uint64 {
	k.mu.Lock()
	defer k.mu.Unlock()
	return k.log.TruncateThrough(through)
}

// Commands returns a copy of the currently retained log commands.
func (k *Kernel) Commands() []Command {
	k.mu.Lock()
	defer k.mu.Unlock()
	return k.log.Entries()
}

// CommandsAfter returns retained commands with Index > after.
func (k *Kernel) CommandsAfter(after uint64) []Command {
	k.mu.Lock()
	defer k.mu.Unlock()
	return k.log.EntriesAfter(after)
}

// RetainedIndices returns the retained log Index values.
func (k *Kernel) RetainedIndices() []uint64 {
	k.mu.Lock()
	defer k.mu.Unlock()
	return k.log.Indices()
}

// RestoreKernel rebuilds a kernel from a canonical snapshot and the
// incremental tail log (commands with Index > snapshot.LastIndex), replaying
// the tail in order. Every unresolved message in the snapshot is preserved.
func RestoreKernel(cfg Config, snapshotBytes []byte, tail []Command) (*Kernel, error) {
	snapshot, err := DecodeSnapshot(snapshotBytes)
	if err != nil {
		return nil, err
	}
	state := RestoreState(snapshot)
	log := newLog()
	kernel := &Kernel{cfg: cfg.normalized(), log: log, state: state}

	for _, command := range tail {
		if command.Index <= snapshot.LastIndex {
			continue
		}
		log.AppendEntry(command)
		if _, err := state.Apply(command); err != nil {
			return nil, fmt.Errorf("repqueue: replay tail index %d: %w", command.Index, err)
		}
	}
	return kernel, nil
}

// QueueIDs returns the ready queue head-first.
func (k *Kernel) QueueIDs() []string {
	k.mu.Lock()
	defer k.mu.Unlock()
	return cloneStrings(k.state.queue)
}

// QueueLength returns the number of ready messages.
func (k *Kernel) QueueLength() int {
	k.mu.Lock()
	defer k.mu.Unlock()
	return len(k.state.queue)
}

// ActiveConsumerID returns the SAC active consumer (earliest registered
// online), or "" when none exists. In RoundRobin mode it reports the earliest
// registered consumer for inspection only.
func (k *Kernel) ActiveConsumerID() string {
	k.mu.Lock()
	defer k.mu.Unlock()
	return k.state.activeConsumerID()
}

// Consumers returns the registered consumer table ordered by RegisterSeq.
func (k *Kernel) Consumers() []Consumer {
	k.mu.Lock()
	defer k.mu.Unlock()
	out := make([]Consumer, 0, len(k.state.consumers))
	for _, consumer := range k.state.consumers {
		out = append(out, *consumer)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].RegisterSeq < out[j].RegisterSeq })
	return out
}

// Inflight returns a copy of the messageID -> Delivery table.
func (k *Kernel) Inflight() map[string]Delivery {
	k.mu.Lock()
	defer k.mu.Unlock()
	out := make(map[string]Delivery, len(k.state.inflight))
	for id, delivery := range k.state.inflight {
		out[id] = delivery
	}
	return out
}

// InflightCount returns the number of unacked deliveries.
func (k *Kernel) InflightCount() int {
	k.mu.Lock()
	defer k.mu.Unlock()
	return len(k.state.inflight)
}

// ConsumerDeliveries returns per-consumer dispatch-order message ID lists.
func (k *Kernel) ConsumerDeliveries() map[string][]string {
	k.mu.Lock()
	defer k.mu.Unlock()
	out := make(map[string][]string, len(k.state.byConsumer))
	for consumerID, ids := range k.state.byConsumer {
		out[consumerID] = cloneStrings(ids)
	}
	return out
}

// DLQ returns the dead-letter delivery list in transfer order.
func (k *Kernel) DLQ() []DLQItem {
	k.mu.Lock()
	defer k.mu.Unlock()
	return append([]DLQItem(nil), k.state.dlq...)
}

// DLQCount returns the number of dead-letter pending messages.
func (k *Kernel) DLQCount() int {
	k.mu.Lock()
	defer k.mu.Unlock()
	return len(k.state.dlq)
}

// DLQReasonCounts returns dead-letter counts grouped by reason.
func (k *Kernel) DLQReasonCounts() map[string]int {
	k.mu.Lock()
	defer k.mu.Unlock()
	return cloneIntCounts(k.state.dlqCounts)
}

// Message returns a copy of a live message.
func (k *Kernel) Message(id string) (Message, bool) {
	k.mu.Lock()
	defer k.mu.Unlock()
	message, ok := k.state.messages[id]
	if !ok {
		return Message{}, false
	}
	return message.clone(), true
}
