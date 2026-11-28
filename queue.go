package quorum

import (
	"fmt"
	"sort"
	"time"
)

// Queue is a single ordered queue. All fields must be accessed while holding
// the owning broker's mutex.
type Queue struct {
	broker         *Broker
	cfg            QueueConfig
	nextIndex      Index
	nextRegister   uint64
	ready          []*resident
	residents      map[Index]*resident
	inflight       map[DeliveryTag]*deliveryRecord
	consumers      map[string]*consumerState
	activeConsumer string
	lastByPriority map[int]string
	readyBytes     int64
}

type resident struct {
	msg        Message
	state      MessageState
	tag        DeliveryTag
	consumerID string
}

type deliveryRecord struct {
	tag        DeliveryTag
	consumerID string
	item       *resident
}

type consumerState struct {
	info        ConsumerInfo
	outstanding []DeliveryTag
}

// Name returns the queue name.
func (q *Queue) Name() string {
	return q.cfg.Name
}

// Config returns a copy of the queue configuration.
func (q *Queue) Config() QueueConfig {
	return q.cfg
}

// Broker returns the broker that owns this queue.
func (q *Queue) Broker() *Broker {
	return q.broker
}

// Publish appends a message to the queue. Index and ID are assigned by the
// queue. With drop-head overflow, the return value still describes the
// accepted publish even if this message is immediately dead-lettered.
func (q *Queue) Publish(msg Message) (Message, error) {
	q.broker.mu.Lock()
	defer q.broker.mu.Unlock()
	return q.publishLocked(msg)
}

func (q *Queue) publishLocked(msg Message) (Message, error) {
	published, _, err := q.publishDetailedLocked(msg)
	return published, err
}

func (q *Queue) publishDetailedLocked(msg Message) (Message, []DeadLetterReceipt, error) {
	size := messageSize(msg)
	if q.cfg.Overflow == OverflowRejectPublish && q.wouldExceedReadyLocked(1, size) {
		return Message{}, nil, fmt.Errorf("%w: %s", ErrQueueFull, q.cfg.Name)
	}

	index := q.nextIndex
	if index == 0 {
		index = 1
	}
	q.nextIndex = index + 1
	published := prepareMessage(msg, index, q.now(), q.cfg.MessageTTL, false)
	if msg.ID == "" {
		published.ID = fmt.Sprintf("%s-%d", q.cfg.Name, uint64(index))
	}
	if published.XDeath != nil {
		if published.Headers == nil {
			published.Headers = make(Headers)
		}
		published.Headers[xDeathHeader] = cloneDeaths(published.XDeath)
	}

	item := &resident{msg: published, state: StateReady}
	q.residents[index] = item
	q.ready = append(q.ready, item)
	q.readyBytes += messageSize(published)

	var deadLettered []DeadLetterReceipt
	if q.cfg.Overflow == OverflowDropHead {
		deadLettered = q.enforceOverflowLocked()
	}
	if resident, ok := q.residents[index]; ok {
		return cloneMessage(resident.msg), deadLettered, nil
	}
	return cloneMessage(published), deadLettered, nil
}

func (q *Queue) now() time.Time {
	if q.cfg.Now != nil {
		return q.cfg.Now()
	}
	return time.Now()
}

func (q *Queue) wouldExceedReadyLocked(extraCount int, extraBytes int64) bool {
	if q.cfg.MaxLength > 0 && len(q.ready)+extraCount > q.cfg.MaxLength {
		return true
	}
	if q.cfg.MaxLengthBytes > 0 && q.readyBytes+extraBytes > q.cfg.MaxLengthBytes {
		return true
	}
	return false
}

func (q *Queue) overLimitReadyLocked() bool {
	if q.cfg.MaxLength > 0 && len(q.ready) > q.cfg.MaxLength {
		return true
	}
	if q.cfg.MaxLengthBytes > 0 && q.readyBytes > q.cfg.MaxLengthBytes {
		return true
	}
	return false
}

func (q *Queue) enforceOverflowLocked() []DeadLetterReceipt {
	var receipts []DeadLetterReceipt
	for q.overLimitReadyLocked() && len(q.ready) > 0 {
		item := q.ready[0]
		q.removeReadyFrontLocked()
		receipt, err := q.deadLetterLocked(item, ReasonMaxLength)
		if receipt.ID != "" || receipt.Dropped {
			receipts = append(receipts, receipt)
		}
		if err != nil {
			break
		}
	}
	return receipts
}

func (q *Queue) removeReadyFrontLocked() *resident {
	if len(q.ready) == 0 {
		return nil
	}
	item := q.ready[0]
	q.ready[0] = nil
	q.ready = q.ready[1:]
	q.readyBytes -= messageSize(item.msg)
	if q.readyBytes < 0 {
		q.readyBytes = 0
	}
	item.state = StateReady
	return item
}

func (q *Queue) prependReadyLocked(items []*resident) {
	if len(items) == 0 {
		return
	}
	ready := make([]*resident, 0, len(items)+len(q.ready))
	ready = append(ready, items...)
	ready = append(ready, q.ready...)
	q.ready = ready
	for _, item := range items {
		item.state = StateReady
		item.tag = 0
		item.consumerID = ""
		q.readyBytes += messageSize(item.msg)
	}
}

func (q *Queue) removeResidentLocked(item *resident) {
	if item == nil {
		return
	}
	current, ok := q.residents[item.msg.Index]
	if ok && current == item {
		delete(q.residents, item.msg.Index)
	}
	delete(q.inflight, item.tag)
	item.state = "removed"
}

// RegisterConsumer registers a consumer. Registration order is monotonic and
// is used to break priority ties, including SAC active-consumer selection.
func (q *Queue) RegisterConsumer(cfg ConsumerConfig) (ConsumerInfo, error) {
	q.broker.mu.Lock()
	defer q.broker.mu.Unlock()
	q.nextRegister++
	if cfg.ID == "" {
		cfg.ID = fmt.Sprintf("consumer-%d", q.nextRegister)
	}
	if _, exists := q.consumers[cfg.ID]; exists {
		return ConsumerInfo{}, fmt.Errorf("%w: %s", ErrConsumerExists, cfg.ID)
	}
	state := &consumerState{
		info: ConsumerInfo{
			ID:          cfg.ID,
			Priority:    cfg.Priority,
			Prefetch:    cfg.Prefetch,
			RegisterSeq: q.nextRegister,
		},
	}
	q.consumers[cfg.ID] = state
	if q.cfg.SAC && q.activeConsumer == "" {
		q.selectActiveLocked()
	} else if q.cfg.SAC {
		active := q.consumers[q.activeConsumer]
		if active != nil && len(active.outstanding) == 0 && consumerOutranks(state, active) {
			q.activeConsumer = state.info.ID
		}
	}
	return q.consumerInfoLocked(state), nil
}

func consumerOutranks(left, right *consumerState) bool {
	if left.info.Priority != right.info.Priority {
		return left.info.Priority > right.info.Priority
	}
	return left.info.RegisterSeq < right.info.RegisterSeq
}

// CancelConsumer removes a consumer and rolls back every unacknowledged
// delivery. In SAC mode this immediately elects the next active consumer.
func (q *Queue) CancelConsumer(id string) (RollbackResult, error) {
	q.broker.mu.Lock()
	defer q.broker.mu.Unlock()
	return q.removeConsumerLocked(id)
}

// DisconnectConsumer is an alias for CancelConsumer. Both paths use the same
// rollback semantics.
func (q *Queue) DisconnectConsumer(id string) (RollbackResult, error) {
	return q.CancelConsumer(id)
}

func (q *Queue) removeConsumerLocked(id string) (RollbackResult, error) {
	state, ok := q.consumers[id]
	if !ok {
		return RollbackResult{}, fmt.Errorf("%w: %s", ErrConsumerNotFound, id)
	}
	delete(q.consumers, id)

	items := make([]*resident, 0, len(state.outstanding))
	for _, tag := range state.outstanding {
		record := q.inflight[tag]
		if record == nil {
			continue
		}
		delete(q.inflight, tag)
		record.item.tag = 0
		record.item.consumerID = ""
		items = append(items, record.item)
	}
	state.outstanding = nil

	var result RollbackResult
	survivors := make([]*resident, 0, len(items))
	for _, item := range items {
		item.msg.DeliveryCount++
		if q.overDeliveryLimitLocked(item.msg.DeliveryCount) {
			receipt, err := q.deadLetterLocked(item, ReasonDeliveryLimit)
			if receipt.ID != "" || receipt.Dropped {
				result.DeadLettered = append(result.DeadLettered, receipt)
			}
			if receipt.Dropped {
				result.Dropped = append(result.Dropped, cloneMessage(receipt.Message))
			}
			if err != nil {
				return result, err
			}
			continue
		}
		survivors = append(survivors, item)
	}
	q.prependReadyLocked(survivors)
	for _, item := range survivors {
		result.Requeued = append(result.Requeued, cloneMessage(item.msg))
	}

	if q.activeConsumer == id {
		q.activeConsumer = ""
	}
	if q.cfg.SAC {
		q.selectActiveLocked()
	}
	return result, nil
}

func (q *Queue) overDeliveryLimitLocked(count int) bool {
	return q.cfg.DeliveryLimit > 0 && count > q.cfg.DeliveryLimit
}

// Dispatch fills all currently available consumer prefetch slots. It returns
// deliveries in queue order.
func (q *Queue) Dispatch() []Delivery {
	return q.DispatchN(-1)
}

// DispatchN dispatches at most n messages. A negative n means unlimited.
func (q *Queue) DispatchN(n int) []Delivery {
	q.broker.mu.Lock()
	defer q.broker.mu.Unlock()
	if n == 0 {
		return nil
	}
	q.expireReadyLocked(q.now())

	deliveries := make([]Delivery, 0)
	for len(q.ready) > 0 && (n < 0 || len(deliveries) < n) {
		consumer := q.nextConsumerLocked()
		if consumer == nil {
			break
		}
		item := q.removeReadyFrontLocked()
		if item == nil {
			break
		}
		tag := q.broker.nextDeliveryTag()
		item.state = StateInFlight
		item.tag = tag
		item.consumerID = consumer.info.ID
		q.inflight[tag] = &deliveryRecord{tag: tag, consumerID: consumer.info.ID, item: item}
		consumer.outstanding = append(consumer.outstanding, tag)
		deliveries = append(deliveries, Delivery{
			ConsumerID: consumer.info.ID,
			Tag:        tag,
			Message:    cloneMessage(item.msg),
		})
	}
	return deliveries
}

func (q *Queue) nextConsumerLocked() *consumerState {
	if q.cfg.SAC {
		if q.activeConsumer == "" {
			q.selectActiveLocked()
		}
		state := q.consumers[q.activeConsumer]
		if state == nil || !hasPrefetchCapacity(state) {
			return nil
		}
		return state
	}
	return q.nextPriorityConsumerLocked()
}

func (q *Queue) nextPriorityConsumerLocked() *consumerState {
	all := q.sortedConsumersLocked()
	if len(all) == 0 {
		return nil
	}
	priorities := make([]int, 0)
	for _, state := range all {
		if len(priorities) == 0 || priorities[len(priorities)-1] != state.info.Priority {
			priorities = append(priorities, state.info.Priority)
		}
	}
	for _, priority := range priorities {
		group := make([]*consumerState, 0)
		for _, state := range all {
			if state.info.Priority == priority {
				group = append(group, state)
			}
		}
		start := 0
		if lastID := q.lastByPriority[priority]; lastID != "" {
			for i, state := range group {
				if state.info.ID == lastID {
					start = (i + 1) % len(group)
					break
				}
			}
		}
		for offset := 0; offset < len(group); offset++ {
			state := group[(start+offset)%len(group)]
			if !hasPrefetchCapacity(state) {
				continue
			}
			q.lastByPriority[priority] = state.info.ID
			return state
		}
	}
	return nil
}

func hasPrefetchCapacity(state *consumerState) bool {
	if state.info.Prefetch <= 0 {
		return true
	}
	return len(state.outstanding) < state.info.Prefetch
}

func (q *Queue) sortedConsumersLocked() []*consumerState {
	out := make([]*consumerState, 0, len(q.consumers))
	for _, state := range q.consumers {
		out = append(out, state)
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].info.Priority != out[j].info.Priority {
			return out[i].info.Priority > out[j].info.Priority
		}
		return out[i].info.RegisterSeq < out[j].info.RegisterSeq
	})
	return out
}

func (q *Queue) selectActiveLocked() {
	if !q.cfg.SAC {
		q.activeConsumer = ""
		return
	}
	if state := q.consumers[q.activeConsumer]; state != nil {
		return
	}
	all := q.sortedConsumersLocked()
	if len(all) == 0 {
		q.activeConsumer = ""
		return
	}
	q.activeConsumer = all[0].info.ID
}

func (q *Queue) consumerInfoLocked(state *consumerState) ConsumerInfo {
	info := state.info
	info.Unacked = len(state.outstanding)
	info.Active = q.cfg.SAC && q.activeConsumer == state.info.ID
	return info
}

// Ack acknowledges one delivery, or all deliveries up to and including tag
// when multiple is true. tag 0 with multiple true acknowledges every
// outstanding delivery for the consumer.
func (q *Queue) Ack(consumerID string, tag DeliveryTag, multiple bool) (AckResult, error) {
	q.broker.mu.Lock()
	defer q.broker.mu.Unlock()
	state, ok := q.consumers[consumerID]
	if !ok {
		return AckResult{}, fmt.Errorf("%w: %s", ErrConsumerNotFound, consumerID)
	}
	records, err := q.takeDeliveriesLocked(state, tag, multiple)
	if err != nil {
		return AckResult{}, err
	}
	result := AckResult{Acked: make([]Message, 0, len(records))}
	for _, record := range records {
		delete(q.inflight, record.tag)
		item := record.item
		item.tag = 0
		item.consumerID = ""
		result.Acked = append(result.Acked, cloneMessage(item.msg))
		q.removeResidentLocked(item)
	}
	return result, nil
}

// Nack negatively acknowledges one delivery or a batch, optionally requeueing.
// With requeue=false the message is dead-lettered as rejected directly and
// delivery_count is not incremented.
func (q *Queue) Nack(consumerID string, tag DeliveryTag, multiple, requeue bool) (NackResult, error) {
	q.broker.mu.Lock()
	defer q.broker.mu.Unlock()
	state, ok := q.consumers[consumerID]
	if !ok {
		return NackResult{}, fmt.Errorf("%w: %s", ErrConsumerNotFound, consumerID)
	}
	records, err := q.takeDeliveriesLocked(state, tag, multiple)
	if err != nil {
		return NackResult{}, err
	}

	var result NackResult
	survivors := make([]*resident, 0, len(records))
	for _, record := range records {
		delete(q.inflight, record.tag)
		item := record.item
		item.tag = 0
		item.consumerID = ""
		if !requeue {
			receipt, deadErr := q.deadLetterLocked(item, ReasonRejected)
			if receipt.ID != "" || receipt.Dropped {
				result.DeadLettered = append(result.DeadLettered, receipt)
			}
			if receipt.Dropped {
				result.Dropped = append(result.Dropped, cloneMessage(receipt.Message))
			}
			if deadErr != nil {
				return result, deadErr
			}
			continue
		}
		item.msg.DeliveryCount++
		if q.overDeliveryLimitLocked(item.msg.DeliveryCount) {
			receipt, deadErr := q.deadLetterLocked(item, ReasonDeliveryLimit)
			if receipt.ID != "" || receipt.Dropped {
				result.DeadLettered = append(result.DeadLettered, receipt)
			}
			if receipt.Dropped {
				result.Dropped = append(result.Dropped, cloneMessage(receipt.Message))
			}
			if deadErr != nil {
				return result, deadErr
			}
			continue
		}
		survivors = append(survivors, item)
	}
	q.prependReadyLocked(survivors)
	for _, item := range survivors {
		result.Requeued = append(result.Requeued, cloneMessage(item.msg))
	}
	return result, nil
}

// Reject rejects one delivery. Reject is the non-batch form of Nack.
func (q *Queue) Reject(consumerID string, tag DeliveryTag, requeue bool) (NackResult, error) {
	return q.Nack(consumerID, tag, false, requeue)
}

func (q *Queue) takeDeliveriesLocked(state *consumerState, tag DeliveryTag, multiple bool) ([]*deliveryRecord, error) {
	if !multiple {
		record := q.inflight[tag]
		if record == nil || record.consumerID != state.info.ID {
			return nil, fmt.Errorf("%w: %d", ErrDeliveryTagNotFound, tag)
		}
		q.removeOutstandingLocked(state, func(candidate DeliveryTag) bool { return candidate == tag })
		return []*deliveryRecord{record}, nil
	}

	if tag == 0 {
		records := make([]*deliveryRecord, 0, len(state.outstanding))
		for _, outstandingTag := range state.outstanding {
			if record := q.inflight[outstandingTag]; record != nil && record.consumerID == state.info.ID {
				records = append(records, record)
			}
		}
		state.outstanding = nil
		return records, nil
	}

	found := false
	for _, outstandingTag := range state.outstanding {
		if outstandingTag == tag {
			found = true
			break
		}
	}
	if !found {
		return nil, fmt.Errorf("%w: %d", ErrDeliveryTagNotFound, tag)
	}
	records := make([]*deliveryRecord, 0)
	for _, outstandingTag := range state.outstanding {
		if outstandingTag > tag {
			continue
		}
		if record := q.inflight[outstandingTag]; record != nil && record.consumerID == state.info.ID {
			records = append(records, record)
		}
	}
	q.removeOutstandingLocked(state, func(candidate DeliveryTag) bool { return candidate <= tag })
	return records, nil
}

func (q *Queue) removeOutstandingLocked(state *consumerState, remove func(DeliveryTag) bool) {
	out := state.outstanding[:0]
	for _, tag := range state.outstanding {
		if remove(tag) {
			continue
		}
		out = append(out, tag)
	}
	state.outstanding = out
}

// Expire removes expired ready messages and dead-letters them with reason
// expired. In-flight messages are not expired.
func (q *Queue) Expire() []DeadLetterReceipt {
	return q.ExpireAt(q.now())
}

// ExpireAt is Expire with an explicit clock value.
func (q *Queue) ExpireAt(now time.Time) []DeadLetterReceipt {
	q.broker.mu.Lock()
	defer q.broker.mu.Unlock()
	return q.expireReadyLocked(now)
}

func (q *Queue) expireReadyLocked(now time.Time) []DeadLetterReceipt {
	if len(q.ready) == 0 {
		return nil
	}
	kept := make([]*resident, 0, len(q.ready))
	var expired []*resident
	for _, item := range q.ready {
		if !item.msg.ExpiresAt.IsZero() && !now.Before(item.msg.ExpiresAt) {
			q.readyBytes -= messageSize(item.msg)
			expired = append(expired, item)
			continue
		}
		kept = append(kept, item)
	}
	q.ready = kept
	if q.readyBytes < 0 {
		q.readyBytes = 0
	}
	var receipts []DeadLetterReceipt
	for _, item := range expired {
		receipt, _ := q.deadLetterLocked(item, ReasonExpired)
		if receipt.ID != "" || receipt.Dropped {
			receipts = append(receipts, receipt)
		}
	}
	return receipts
}

// Length returns the number of ready messages, matching AMQP messages_ready.
func (q *Queue) Length() int {
	q.broker.mu.Lock()
	defer q.broker.mu.Unlock()
	return len(q.ready)
}

// ReadyMessages returns ready messages in queue order.
func (q *Queue) ReadyMessages() []Message {
	q.broker.mu.Lock()
	defer q.broker.mu.Unlock()
	out := make([]Message, 0, len(q.ready))
	for _, item := range q.ready {
		out = append(out, cloneMessage(item.msg))
	}
	return out
}

// InFlightDeliveries returns unacknowledged deliveries ordered by tag.
func (q *Queue) InFlightDeliveries() []Delivery {
	q.broker.mu.Lock()
	defer q.broker.mu.Unlock()
	tags := make([]DeliveryTag, 0, len(q.inflight))
	for tag := range q.inflight {
		tags = append(tags, tag)
	}
	sort.Slice(tags, func(i, j int) bool { return tags[i] < tags[j] })
	out := make([]Delivery, 0, len(tags))
	for _, tag := range tags {
		record := q.inflight[tag]
		out = append(out, Delivery{
			ConsumerID: record.consumerID,
			Tag:        tag,
			Message:    cloneMessage(record.item.msg),
		})
	}
	return out
}

// Consumers returns a priority-ordered consumer view.
func (q *Queue) Consumers() []ConsumerInfo {
	q.broker.mu.Lock()
	defer q.broker.mu.Unlock()
	all := q.sortedConsumersLocked()
	out := make([]ConsumerInfo, 0, len(all))
	for _, state := range all {
		out = append(out, q.consumerInfoLocked(state))
	}
	return out
}

// ActiveConsumer returns the SAC active consumer, if one exists.
func (q *Queue) ActiveConsumer() (string, bool) {
	q.broker.mu.Lock()
	defer q.broker.mu.Unlock()
	if !q.cfg.SAC || q.activeConsumer == "" {
		return "", false
	}
	return q.activeConsumer, true
}

// LastIndex returns the last replicated index assigned by this queue.
func (q *Queue) LastIndex() Index {
	q.broker.mu.Lock()
	defer q.broker.mu.Unlock()
	if q.nextIndex == 0 {
		return 0
	}
	return q.nextIndex - 1
}

// PendingDeadLetters returns uncommitted transactions whose source is this
// queue.
func (q *Queue) PendingDeadLetters() []PendingDeadLetter {
	q.broker.mu.Lock()
	defer q.broker.mu.Unlock()
	var out []PendingDeadLetter
	for _, txn := range q.broker.pending {
		if txn.source == q {
			out = append(out, txn.pendingView())
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ID < out[j].ID })
	return out
}

// ConfirmDeadLetter confirms a dead-letter transaction.
func (q *Queue) ConfirmDeadLetter(id string) error {
	return q.broker.ConfirmDeadLetter(id)
}

// RollbackDeadLetter restores the source message of a pending transaction.
func (q *Queue) RollbackDeadLetter(id string) error {
	return q.broker.RollbackDeadLetter(id)
}

// Snapshot returns a consistent view of queue state.
func (q *Queue) Snapshot() QueueSnapshot {
	q.broker.mu.Lock()
	defer q.broker.mu.Unlock()
	snapshot := QueueSnapshot{
		Name:               q.cfg.Name,
		SAC:                q.cfg.SAC,
		Ready:              len(q.ready),
		InFlight:           len(q.inflight),
		PendingDeadLetters: 0,
		ReadyBytes:         q.readyBytes,
		LastIndex:          q.lastIndexLocked(),
		ActiveConsumerID:   q.activeConsumer,
		Consumers:          make([]ConsumerInfo, 0, len(q.consumers)),
		Messages:           make([]SnapshotMessage, 0, len(q.residents)),
	}
	for _, state := range q.sortedConsumersLocked() {
		snapshot.Consumers = append(snapshot.Consumers, q.consumerInfoLocked(state))
	}
	seen := make(map[Index]struct{}, len(q.residents))
	for _, item := range q.ready {
		seen[item.msg.Index] = struct{}{}
		snapshot.Messages = append(snapshot.Messages, SnapshotMessage{
			Message: cloneMessage(item.msg),
			State:   StateReady,
		})
	}
	tags := make([]DeliveryTag, 0, len(q.inflight))
	for tag := range q.inflight {
		tags = append(tags, tag)
	}
	sort.Slice(tags, func(i, j int) bool { return tags[i] < tags[j] })
	for _, tag := range tags {
		record := q.inflight[tag]
		seen[record.item.msg.Index] = struct{}{}
		snapshot.Messages = append(snapshot.Messages, SnapshotMessage{
			Message:     cloneMessage(record.item.msg),
			State:       StateInFlight,
			DeliveryTag: tag,
			ConsumerID:  record.consumerID,
		})
	}
	indexes := make([]Index, 0)
	for index, item := range q.residents {
		if _, ok := seen[index]; ok {
			continue
		}
		if item.state == StatePendingDeadLetter {
			indexes = append(indexes, index)
		}
	}
	sort.Slice(indexes, func(i, j int) bool { return indexes[i] < indexes[j] })
	for _, index := range indexes {
		item := q.residents[index]
		snapshot.Messages = append(snapshot.Messages, SnapshotMessage{
			Message: cloneMessage(item.msg),
			State:   StatePendingDeadLetter,
		})
	}
	for _, txn := range q.broker.pending {
		if txn.source == q {
			snapshot.PendingDeadLetters++
		}
	}
	return snapshot
}

func (q *Queue) lastIndexLocked() Index {
	if q.nextIndex == 0 {
		return 0
	}
	return q.nextIndex - 1
}
