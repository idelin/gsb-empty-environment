package repqueue

import (
	"fmt"
	"sort"
)

// State is the deterministic replicated queue state machine. It is safe for
// concurrent use only through Kernel, which serializes Apply calls; State
// itself is not internally synchronized.
type State struct {
	mode          Mode
	deliveryLimit int

	appliedIndex uint64
	nextRegSeq   uint64
	rrCursorSeq  uint64

	// messages holds every live message: queued, in-flight and dead-lettered.
	// Acked messages are deleted so snapshots stay compact.
	messages map[string]*Message
	// queue is the ready queue; queue[0] is the head (next to dispatch).
	queue []string
	// inflight maps message ID -> active delivery lease.
	inflight map[string]Delivery
	// byConsumer records each consumer's in-flight message IDs in dispatch
	// order. This order is the "original relative order" used by failover.
	byConsumer map[string][]string
	// consumers is the currently registered/online consumer table.
	consumers map[string]*Consumer
	// dlq is the deterministic dead-letter delivery list in transfer order.
	dlq []DLQItem
	// dlqCounts counts dead-letter transfers by reason.
	dlqCounts map[string]int
}

func newState(cfg Config) *State {
	cfg = cfg.normalized()
	return &State{
		mode:          cfg.Mode,
		deliveryLimit: cfg.DeliveryLimit,
		messages:      make(map[string]*Message),
		inflight:      make(map[string]Delivery),
		byConsumer:    make(map[string][]string),
		consumers:     make(map[string]*Consumer),
		dlqCounts:     make(map[string]int),
	}
}

// AppliedIndex returns the LogIndex of the last applied command.
func (s *State) AppliedIndex() uint64 { return s.appliedIndex }

// Mode returns the configured scheduling mode.
func (s *State) Mode() Mode { return s.mode }

// DeliveryLimit returns the configured delivery limit (<=0 means unlimited).
func (s *State) DeliveryLimit() int { return s.deliveryLimit }

// Apply applies one replicated command in log order. Apply is deterministic:
// the same command stream on identical initial states yields identical state.
func (s *State) Apply(cmd Command) (*ApplyResult, error) {
	s.appliedIndex = cmd.Index
	switch cmd.Kind {
	case CmdEnqueue:
		return s.applyEnqueue(cmd)
	case CmdCheckout:
		return s.applyCheckout(cmd)
	case CmdAck:
		return s.applyAck(cmd)
	case CmdReturn:
		return s.applyReturn(cmd)
	case CmdConsumerUp:
		return s.applyConsumerUp(cmd)
	case CmdConsumerDown:
		return s.applyConsumerDown(cmd)
	default:
		return nil, fmt.Errorf("repqueue: unknown command kind %d", cmd.Kind)
	}
}

func (s *State) applyEnqueue(cmd Command) (*ApplyResult, error) {
	if cmd.MessageID == "" {
		return nil, fmt.Errorf("repqueue: enqueue requires a message id at index %d", cmd.Index)
	}
	if _, exists := s.messages[cmd.MessageID]; exists {
		return nil, fmt.Errorf("repqueue: duplicate message id %q at index %d", cmd.MessageID, cmd.Index)
	}
	message := &Message{
		ID:           cmd.MessageID,
		Body:         append(make([]byte, 0, len(cmd.Body)), cmd.Body...),
		Headers:      cloneHeaders(cmd.Headers),
		EnqueueIndex: cmd.Index,
	}
	s.messages[message.ID] = message
	s.queue = append(s.queue, message.ID)
	return &ApplyResult{Kind: CmdEnqueue}, nil
}

func (s *State) applyConsumerUp(cmd Command) (*ApplyResult, error) {
	id := cmd.ConsumerID
	if id == "" {
		return nil, fmt.Errorf("repqueue: consumer-up requires an id at index %d", cmd.Index)
	}
	if _, exists := s.consumers[id]; exists {
		return nil, fmt.Errorf("%w: %q", ErrConsumerAlreadyRegistered, id)
	}
	s.nextRegSeq++
	s.consumers[id] = &Consumer{
		ID:          id,
		RegisterSeq: s.nextRegSeq,
		UpIndex:     cmd.Index,
	}
	return &ApplyResult{Kind: CmdConsumerUp}, nil
}

// activeConsumerID returns the earliest registered online consumer, which is
// the SAC active consumer. An empty string means no registered consumer.
func (s *State) activeConsumerID() string {
	var best *Consumer
	for _, consumer := range s.consumers {
		if best == nil || consumer.RegisterSeq < best.RegisterSeq {
			best = consumer
		}
	}
	if best == nil {
		return ""
	}
	return best.ID
}

// pickRoundRobin returns the next consumer in fair registration-order
// rotation after rrCursorSeq, wrapping around.
func (s *State) pickRoundRobin() string {
	ordered := make([]*Consumer, 0, len(s.consumers))
	for _, consumer := range s.consumers {
		ordered = append(ordered, consumer)
	}
	sort.Slice(ordered, func(i, j int) bool {
		return ordered[i].RegisterSeq < ordered[j].RegisterSeq
	})
	if len(ordered) == 0 {
		return ""
	}
	for _, consumer := range ordered {
		if consumer.RegisterSeq > s.rrCursorSeq {
			return consumer.ID
		}
	}
	return ordered[0].ID
}

func (s *State) applyCheckout(cmd Command) (*ApplyResult, error) {
	max := cmd.Max
	if max <= 0 {
		max = len(s.queue)
	}
	if max > len(s.queue) {
		max = len(s.queue)
	}

	consumerID := cmd.ConsumerID
	schedulerChosen := consumerID == ""
	if schedulerChosen {
		if s.mode == SAC {
			consumerID = s.activeConsumerID()
		} else {
			consumerID = s.pickRoundRobin()
		}
	} else if _, ok := s.consumers[consumerID]; !ok {
		return nil, fmt.Errorf("%w: %q (checkout at index %d)", ErrUnknownConsumer, consumerID, cmd.Index)
	}

	result := &CheckoutResult{ConsumerID: consumerID}
	if consumerID == "" || max == 0 {
		// No consumer, or nothing queued: a standby SAC pull receives zero
		// messages rather than stealing the active consumer's work.
		if !schedulerChosen && s.mode == SAC {
			result.ConsumerID = cmd.ConsumerID
		}
		return &ApplyResult{Kind: CmdCheckout, Checkout: result}, nil
	}

	// SAC guard: an explicit checkout from a hot standby never dispatches,
	// even if the standby polls before the active consumer is removed. Log
	// ordering guarantees the ConsumerDown (unregister + failover) command
	// is applied before any post-failover checkout.
	if !schedulerChosen && s.mode == SAC && consumerID != s.activeConsumerID() {
		result.ConsumerID = consumerID
		return &ApplyResult{Kind: CmdCheckout, Checkout: result}, nil
	}

	picked := append([]string(nil), s.queue[:max]...)
	s.queue = s.queue[max:]

	for _, messageID := range picked {
		message := s.messages[messageID]
		if message == nil {
			return nil, fmt.Errorf("repqueue: checkout at index %d references missing message %q", cmd.Index, messageID)
		}
		message.DeliveryCount++
		delivery := Delivery{
			MessageID:     messageID,
			ConsumerID:    consumerID,
			CheckoutIndex: cmd.Index,
			Attempt:       message.DeliveryCount,
		}
		s.inflight[messageID] = delivery
		s.byConsumer[consumerID] = append(s.byConsumer[consumerID], messageID)
		result.Deliveries = append(result.Deliveries, DeliveredMessage{
			Message:  message.clone(),
			Delivery: delivery,
		})
	}

	if s.mode == RoundRobin {
		if consumer, ok := s.consumers[consumerID]; ok && len(result.Deliveries) > 0 {
			s.rrCursorSeq = consumer.RegisterSeq
		}
	}
	return &ApplyResult{Kind: CmdCheckout, Checkout: result}, nil
}

func (s *State) applyAck(cmd Command) (*ApplyResult, error) {
	for _, messageID := range cmd.MessageIDs {
		delivery, ok := s.inflight[messageID]
		if !ok {
			return nil, fmt.Errorf("%w: %q (ack at index %d)", ErrNotInFlight, messageID, cmd.Index)
		}
		if cmd.ConsumerID != "" && delivery.ConsumerID != cmd.ConsumerID {
			return nil, fmt.Errorf("%w: message %q held by %q, acked by %q",
				ErrConsumerMismatch, messageID, delivery.ConsumerID, cmd.ConsumerID)
		}
		s.removeDelivery(messageID, delivery.ConsumerID)
		delete(s.messages, messageID)
	}
	return &ApplyResult{Kind: CmdAck}, nil
}

// removeDelivery drops the lease and removes the message from the consumer's
// ordered dispatch list while preserving the relative order of the rest.
func (s *State) removeDelivery(messageID, consumerID string) {
	delete(s.inflight, messageID)
	ordered := s.byConsumer[consumerID]
	kept := make([]string, 0, len(ordered))
	for _, id := range ordered {
		if id != messageID {
			kept = append(kept, id)
		}
	}
	if len(kept) == 0 {
		delete(s.byConsumer, consumerID)
	} else {
		s.byConsumer[consumerID] = kept
	}
}

// orderByDispatch returns ids sorted by their position in the consumer's
// dispatch order, so batches re-enter the head in original relative order.
func (s *State) orderByDispatch(consumerID string, ids []string) []string {
	position := make(map[string]int, len(s.byConsumer[consumerID]))
	for i, id := range s.byConsumer[consumerID] {
		position[id] = i
	}
	ordered := append([]string(nil), ids...)
	sort.SliceStable(ordered, func(i, j int) bool {
		return position[ordered[i]] < position[ordered[j]]
	})
	return ordered
}

// deadLetter transfers a message to the deterministic DLQ list. The message
// record is retained so the watermark and snapshot keep tracking it.
func (s *State) deadLetter(messageID string, index uint64, reason string) DLQItem {
	message := s.messages[messageID]
	count := 0
	if message != nil {
		count = message.DeliveryCount
	}
	item := DLQItem{
		MessageID:     messageID,
		MovedIndex:    index,
		Reason:        reason,
		DeliveryCount: count,
	}
	s.dlq = append(s.dlq, item)
	s.dlqCounts[reason]++
	return item
}

// settleReturned applies the DeliveryLimit policy to a message whose lease has
// just been removed. It returns the DLQ item and true when the message is
// dead-lettered; otherwise the caller prepends it to the queue head batch.
//
// DeliveryCount was incremented by the preceding Checkout command for this
// attempt. The strict rule "count > DeliveryLimit" implements "超过
// DeliveryLimit 则转入死信": the limit-th failed attempt still requeues,
// the (limit+1)-th dead-letters.
func (s *State) settleReturned(messageID string, index uint64, reason string) (DLQItem, bool) {
	message := s.messages[messageID]
	if s.deliveryLimit > 0 && message != nil && message.DeliveryCount > s.deliveryLimit {
		return s.deadLetter(messageID, index, reason), true
	}
	return DLQItem{}, false
}

func (s *State) applyReturn(cmd Command) (*ApplyResult, error) {
	consumerID := cmd.ConsumerID
	if consumerID == "" {
		return nil, fmt.Errorf("repqueue: return requires a consumer id at index %d", cmd.Index)
	}
	if _, ok := s.consumers[consumerID]; !ok {
		return nil, fmt.Errorf("%w: %q (return at index %d)", ErrUnknownConsumer, consumerID, cmd.Index)
	}
	ids := cmd.MessageIDs
	if len(ids) == 0 {
		ids = append([]string(nil), s.byConsumer[consumerID]...)
	}
	ordered := s.orderByDispatch(consumerID, ids)

	result := &ReturnResult{}
	var requeued []string
	for _, messageID := range ordered {
		delivery, ok := s.inflight[messageID]
		if !ok {
			return nil, fmt.Errorf("%w: %q (return at index %d)", ErrNotInFlight, messageID, cmd.Index)
		}
		if delivery.ConsumerID != consumerID {
			return nil, fmt.Errorf("%w: message %q held by %q, returned by %q",
				ErrConsumerMismatch, messageID, delivery.ConsumerID, consumerID)
		}
		s.removeDelivery(messageID, consumerID)

		if !cmd.Requeue {
			result.DeadLettered = append(result.DeadLettered,
				s.deadLetter(messageID, cmd.Index, nonEmpty(cmd.Reason, "nack")))
			continue
		}
		if item, dead := s.settleReturned(messageID, cmd.Index, nonEmpty(cmd.Reason, "return")); dead {
			result.DeadLettered = append(result.DeadLettered, item)
		} else {
			requeued = append(requeued, messageID)
		}
	}
	if len(requeued) > 0 {
		// Prepend the batch as a unit so original relative order is preserved
		// at the very head of the ready queue.
		s.queue = append(requeued, s.queue...)
	}
	result.RequeuedIDs = requeued
	return &ApplyResult{Kind: CmdReturn, Return: result}, nil
}

// applyConsumerDown atomically unregisters the consumer and fails over all of
// its in-flight messages. Unregistration happens before any requeue/switch
// effect within this single command, so no post-failover dispatch can observe
// the old consumer as active.
func (s *State) applyConsumerDown(cmd Command) (*ApplyResult, error) {
	consumerID := cmd.ConsumerID
	if _, ok := s.consumers[consumerID]; !ok {
		return nil, fmt.Errorf("%w: %q (consumer-down at index %d)", ErrUnknownConsumer, consumerID, cmd.Index)
	}

	delete(s.consumers, consumerID)
	ids := append([]string(nil), s.byConsumer[consumerID]...)
	delete(s.byConsumer, consumerID)

	result := &FailoverResult{ConsumerID: consumerID}
	var requeued []string
	reason := "consumer-down:" + consumerID
	for _, messageID := range ids {
		delivery, ok := s.inflight[messageID]
		if !ok {
			continue
		}
		if delivery.ConsumerID != consumerID {
			return nil, fmt.Errorf("%w: message %q held by %q while failing over %q",
				ErrConsumerMismatch, messageID, delivery.ConsumerID, consumerID)
		}
		delete(s.inflight, messageID)
		if item, dead := s.settleReturned(messageID, cmd.Index, reason); dead {
			result.DeadLettered = append(result.DeadLettered, item)
		} else {
			requeued = append(requeued, messageID)
		}
	}
	if len(requeued) > 0 {
		s.queue = append(requeued, s.queue...)
	}
	result.RequeuedIDs = requeued
	if s.mode == SAC {
		result.NextActive = s.activeConsumerID()
	}
	return &ApplyResult{Kind: CmdConsumerDown, Failover: result}, nil
}

func nonEmpty(value, fallback string) string {
	if value == "" {
		return fallback
	}
	return value
}

// LowestUnackedIndex is the safe truncation watermark: the minimum
// EnqueueIndex occupied by messages that are still unresolved, i.e. currently
// unacked in-flight messages or dead-letter pending messages. Out-of-order
// acks advance the watermark as the oldest unresolved message settles.
//
// When no unresolved message exists it returns the last applied index,
// meaning the whole prefix is eligible for snapshot compaction.
func (s *State) LowestUnackedIndex() uint64 {
	var watermark uint64
	consider := func(index uint64) {
		if index == 0 {
			return
		}
		if watermark == 0 || index < watermark {
			watermark = index
		}
	}
	for messageID := range s.inflight {
		if message := s.messages[messageID]; message != nil {
			consider(message.EnqueueIndex)
		}
	}
	for _, item := range s.dlq {
		if message := s.messages[item.MessageID]; message != nil {
			consider(message.EnqueueIndex)
		} else {
			consider(item.MovedIndex)
		}
	}
	if watermark == 0 {
		return s.appliedIndex
	}
	return watermark
}

// LowestWorkIndex extends the watermark to ready-queue messages as well.
func (s *State) LowestWorkIndex() uint64 {
	watermark := s.LowestUnackedIndex()
	for _, messageID := range s.queue {
		if message := s.messages[messageID]; message != nil {
			if watermark == 0 || message.EnqueueIndex < watermark {
				watermark = message.EnqueueIndex
			}
		}
	}
	return watermark
}

// Snapshot builds a deterministic, value-only snapshot of the state.
func (s *State) Snapshot() *Snapshot {
	snapshot := &Snapshot{
		Version:            snapshotVersion,
		LastIndex:          s.appliedIndex,
		Mode:               s.mode,
		DeliveryLimit:      s.deliveryLimit,
		NextRegSeq:         s.nextRegSeq,
		RRCursorSeq:        s.rrCursorSeq,
		Queue:              cloneStrings(s.queue),
		DLQ:                append([]DLQItem(nil), s.dlq...),
		DLQCounts:          cloneIntCounts(s.dlqCounts),
		ConsumerDeliveries: make(map[string][]string, len(s.byConsumer)),
	}

	messageIDs := make([]string, 0, len(s.messages))
	for id := range s.messages {
		messageIDs = append(messageIDs, id)
	}
	sort.Strings(messageIDs)
	for _, id := range messageIDs {
		snapshot.Messages = append(snapshot.Messages, s.messages[id].clone())
	}

	inflightIDs := make([]string, 0, len(s.inflight))
	for id := range s.inflight {
		inflightIDs = append(inflightIDs, id)
	}
	sort.Strings(inflightIDs)
	for _, id := range inflightIDs {
		snapshot.Inflight = append(snapshot.Inflight, s.inflight[id])
	}

	consumers := make([]*Consumer, 0, len(s.consumers))
	for _, consumer := range s.consumers {
		consumers = append(consumers, consumer)
	}
	sort.Slice(consumers, func(i, j int) bool {
		return consumers[i].RegisterSeq < consumers[j].RegisterSeq
	})
	for _, consumer := range consumers {
		snapshot.Consumers = append(snapshot.Consumers, *consumer)
		snapshot.ConsumerOrder = append(snapshot.ConsumerOrder, consumer.ID)
	}

	for consumerID, ordered := range s.byConsumer {
		snapshot.ConsumerDeliveries[consumerID] = cloneStrings(ordered)
	}
	return snapshot
}

func cloneIntCounts(in map[string]int) map[string]int {
	out := make(map[string]int, len(in))
	for key, value := range in {
		out[key] = value
	}
	return out
}
