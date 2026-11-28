package quorum

import (
	"fmt"
	"time"
)

type deadLetterTxn struct {
	id         string
	source     *Queue
	sourceItem *resident
	original   Message
	reason     DeathReason
	message    Message
	targets    []deadLetterStage
	createdAt  time.Time
}

type deadLetterStage struct {
	queue *Queue
	item  *resident
}

func (txn *deadLetterTxn) pendingView() PendingDeadLetter {
	targetNames := make([]string, 0, len(txn.targets))
	for _, stage := range txn.targets {
		targetNames = append(targetNames, stage.queue.cfg.Name)
	}
	return PendingDeadLetter{
		ID:           txn.id,
		SourceQueue:  txn.source.cfg.Name,
		TargetQueues: targetNames,
		Reason:       txn.reason,
		Message:      cloneMessage(txn.message),
		CreatedAt:    txn.createdAt,
	}
}

// deadLetterLocked implements the source-side transition. The caller has
// already removed the item from ready or in-flight state, but not from
// residents.
func (q *Queue) deadLetterLocked(item *resident, reason DeathReason) (DeadLetterReceipt, error) {
	now := q.now()
	original := cloneMessage(item.msg)
	key := q.cfg.DeadLetterRoutingKey
	if key == "" {
		key = item.msg.RoutingKey
	}
	death := Death{
		Queue:    q.cfg.Name,
		Reason:   reason,
		Count:    1,
		Time:     now,
		Exchange: q.cfg.DeadLetterExchange,
	}
	if key != "" {
		death.RoutingKeys = []string{key}
	}

	visited := make(map[string]struct{}, len(item.msg.XDeath)+1)
	for _, prior := range item.msg.XDeath {
		visited[prior.Queue] = struct{}{}
	}
	item.msg.XDeath = mergeDeath(item.msg.XDeath, death)
	if item.msg.Headers == nil {
		item.msg.Headers = make(Headers)
	}
	item.msg.Headers[xDeathHeader] = cloneDeaths(item.msg.XDeath)

	receipt := DeadLetterReceipt{
		SourceQueue: q.cfg.Name,
		Reason:      reason,
		Message:     cloneMessage(item.msg),
	}
	allTargets := q.broker.routeLocked(q.cfg.DeadLetterExchange, key)
	targets := make([]string, 0, len(allTargets))
	for _, target := range allTargets {
		if target == q.cfg.Name {
			continue
		}
		if _, seen := visited[target]; seen {
			continue
		}
		targets = append(targets, target)
	}
	receipt.TargetQueues = append([]string(nil), targets...)

	if len(targets) == 0 {
		q.removeResidentLocked(item)
		receipt.Dropped = true
		receipt.Committed = true
		return receipt, nil
	}

	// Preflight every target before creating any staged state. If one target
	// cannot accept the message, the source is put back at the queue head so
	// the caller can retry without losing it.
	for _, targetName := range targets {
		target := q.broker.queues[targetName]
		if target.cfg.Overflow == OverflowRejectPublish && target.wouldExceedReadyLocked(1, messageSize(item.msg)) {
			item.msg = original
			q.restoreSourceAtHeadLocked(item)
			return receipt, fmt.Errorf("%w: dead-letter target %s", ErrQueueFull, targetName)
		}
	}

	txn := &deadLetterTxn{
		id:         q.broker.nextTransactionID(),
		source:     q,
		sourceItem: item,
		original:   original,
		reason:     reason,
		message:    cloneMessage(item.msg),
		createdAt:  now,
	}
	for _, targetName := range targets {
		target := q.broker.queues[targetName]
		staged := target.stageDeadLetterLocked(item.msg, now, key)
		txn.targets = append(txn.targets, deadLetterStage{queue: target, item: staged})
	}
	q.broker.pending[txn.id] = txn
	item.state = StatePendingDeadLetter
	receipt.ID = txn.id

	if q.cfg.DeadLetterConfirmation == DeadLetterConfirmAuto {
		if err := q.broker.commitDeadLetterLocked(txn); err != nil {
			return receipt, err
		}
		receipt.Committed = true
	}
	return receipt, nil
}

func (q *Queue) stageDeadLetterLocked(msg Message, now time.Time, key string) *resident {
	index := q.nextIndex
	if index == 0 {
		index = 1
	}
	q.nextIndex = index + 1
	prepared := prepareMessage(msg, index, now, q.cfg.MessageTTL, true)
	prepared.RoutingKey = key
	prepared.DeliveryCount = 0
	return &resident{msg: prepared, state: "staged"}
}

func (q *Queue) restoreSourceAtHeadLocked(item *resident) {
	if item.state != StatePendingDeadLetter && item.state != StateReady && item.state != StateInFlight && item.state != "removed" {
		return
	}
	if current, ok := q.residents[item.msg.Index]; !ok || current != item {
		q.residents[item.msg.Index] = item
	}
	item.state = StateReady
	item.tag = 0
	item.consumerID = ""
	q.prependReadyLocked([]*resident{item})
}

func (b *Broker) commitDeadLetterLocked(txn *deadLetterTxn) error {
	// Capacity can change between staging and manual confirmation. Check again
	// so a rejected target does not lose the source message.
	for _, stage := range txn.targets {
		if stage.queue.cfg.Overflow == OverflowRejectPublish &&
			stage.queue.wouldExceedReadyLocked(1, messageSize(stage.item.msg)) {
			return fmt.Errorf("%w: dead-letter target %s", ErrQueueFull, stage.queue.cfg.Name)
		}
	}

	affected := make([]*Queue, 0, len(txn.targets))
	for _, stage := range txn.targets {
		target := stage.queue
		item := stage.item
		item.state = StateReady
		target.residents[item.msg.Index] = item
		target.ready = append(target.ready, item)
		target.readyBytes += messageSize(item.msg)
		affected = append(affected, target)
	}
	delete(txn.source.residents, txn.sourceItem.msg.Index)
	txn.sourceItem.state = "committed"
	delete(b.pending, txn.id)

	for _, target := range affected {
		if target.cfg.Overflow == OverflowDropHead {
			target.enforceOverflowLocked()
		}
	}
	return nil
}

func (b *Broker) rollbackDeadLetterLocked(txn *deadLetterTxn) {
	// Staged target items were never installed in a queue's resident map, so
	// discarding the transaction is sufficient on the target side.
	if current, ok := txn.source.residents[txn.sourceItem.msg.Index]; ok && current == txn.sourceItem {
		txn.sourceItem.msg = cloneMessage(txn.original)
		txn.sourceItem.state = StatePendingDeadLetter
		txn.source.restoreSourceAtHeadLocked(txn.sourceItem)
	}
	delete(b.pending, txn.id)
}
