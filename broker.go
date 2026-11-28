package quorum

import (
	"fmt"
	"sort"
	"sync"
	"time"
)

// Broker owns queues, direct exchange bindings, and dead-letter transactions.
// Operations on a broker are serialized so queue transitions and cross-queue
// dead-letter commits are atomic with respect to one another.
type Broker struct {
	mu        sync.Mutex
	queues    map[string]*Queue
	exchanges map[string]*directExchange
	pending   map[string]*deadLetterTxn
	nextTag   uint64
	txSeq     uint64
}

type directExchange struct {
	bindings map[string][]string
}

// NewBroker creates an empty broker.
func NewBroker() *Broker {
	return &Broker{
		queues:    make(map[string]*Queue),
		exchanges: make(map[string]*directExchange),
		pending:   make(map[string]*deadLetterTxn),
	}
}

// NewQueue creates a queue on a private broker. Use Broker.DeclareQueue when
// multiple queues need to exchange messages or form dead-letter routes.
func NewQueue(cfg QueueConfig) (*Queue, error) {
	if cfg.Name == "" {
		cfg.Name = "default"
	}
	broker := NewBroker()
	return broker.DeclareQueue(cfg)
}

// DeclareQueue adds a queue. The declaration is immutable after creation.
func (b *Broker) DeclareQueue(cfg QueueConfig) (*Queue, error) {
	if cfg.Name == "" {
		return nil, fmt.Errorf("%w: queue name is required", ErrInvalidConfig)
	}
	if cfg.Overflow == "" {
		cfg.Overflow = OverflowDropHead
	}
	if cfg.Overflow != OverflowDropHead && cfg.Overflow != OverflowRejectPublish {
		return nil, fmt.Errorf("%w: unknown overflow policy %q", ErrInvalidConfig, cfg.Overflow)
	}
	if cfg.DeadLetterConfirmation == "" {
		cfg.DeadLetterConfirmation = DeadLetterConfirmAuto
	}
	if cfg.DeadLetterConfirmation != DeadLetterConfirmAuto && cfg.DeadLetterConfirmation != DeadLetterConfirmManual {
		return nil, fmt.Errorf("%w: unknown dead-letter confirmation %q", ErrInvalidConfig, cfg.DeadLetterConfirmation)
	}
	if cfg.Now == nil {
		cfg.Now = time.Now
	}

	b.mu.Lock()
	defer b.mu.Unlock()
	if _, exists := b.queues[cfg.Name]; exists {
		return nil, fmt.Errorf("%w: %s", ErrQueueExists, cfg.Name)
	}
	queue := &Queue{
		broker:         b,
		cfg:            cfg,
		residents:      make(map[Index]*resident),
		inflight:       make(map[DeliveryTag]*deliveryRecord),
		consumers:      make(map[string]*consumerState),
		lastByPriority: make(map[int]string),
	}
	b.queues[cfg.Name] = queue
	return queue, nil
}

// Queue returns a declared queue.
func (b *Broker) Queue(name string) (*Queue, bool) {
	b.mu.Lock()
	defer b.mu.Unlock()
	queue, ok := b.queues[name]
	return queue, ok
}

// QueueNames returns the names of all queues in sorted order.
func (b *Broker) QueueNames() []string {
	b.mu.Lock()
	defer b.mu.Unlock()
	names := make([]string, 0, len(b.queues))
	for name := range b.queues {
		names = append(names, name)
	}
	sort.Strings(names)
	return names
}

// DeclareExchange declares a direct exchange. Declaring an existing exchange
// is idempotent.
func (b *Broker) DeclareExchange(name string) error {
	if name == "" {
		return fmt.Errorf("%w: exchange name is required", ErrInvalidConfig)
	}
	b.mu.Lock()
	defer b.mu.Unlock()
	if _, exists := b.exchanges[name]; !exists {
		b.exchanges[name] = &directExchange{bindings: make(map[string][]string)}
	}
	return nil
}

// Bind binds a queue to a direct exchange routing key. Duplicate bindings are
// ignored.
func (b *Broker) Bind(exchange, routingKey, queueName string) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.bindLocked(exchange, routingKey, queueName)
}

// BindQueue is an alias for Bind.
func (b *Broker) BindQueue(exchange, routingKey, queueName string) error {
	return b.Bind(exchange, routingKey, queueName)
}

func (b *Broker) bindLocked(exchange, routingKey, queueName string) error {
	exchangeState, ok := b.exchanges[exchange]
	if !ok {
		return fmt.Errorf("%w: %s", ErrExchangeNotFound, exchange)
	}
	if _, ok := b.queues[queueName]; !ok {
		return fmt.Errorf("%w: %s", ErrQueueNotFound, queueName)
	}
	for _, bound := range exchangeState.bindings[routingKey] {
		if bound == queueName {
			return nil
		}
	}
	exchangeState.bindings[routingKey] = append(exchangeState.bindings[routingKey], queueName)
	return nil
}

// Unbind removes a direct binding.
func (b *Broker) Unbind(exchange, routingKey, queueName string) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	exchangeState, ok := b.exchanges[exchange]
	if !ok {
		return fmt.Errorf("%w: %s", ErrExchangeNotFound, exchange)
	}
	bound := exchangeState.bindings[routingKey]
	for i, name := range bound {
		if name == queueName {
			exchangeState.bindings[routingKey] = append(bound[:i], bound[i+1:]...)
			return nil
		}
	}
	return nil
}

// Publish routes a message through a direct exchange. Unroutable messages are
// dropped, matching the dead-letter behavior of the queue state machine.
func (b *Broker) Publish(exchange, routingKey string, msg Message) ([]PublishReceipt, error) {
	b.mu.Lock()
	defer b.mu.Unlock()
	targets := b.routeLocked(exchange, routingKey)
	receipts := make([]PublishReceipt, 0, len(targets))
	if msg.RoutingKey == "" {
		msg.RoutingKey = routingKey
	}
	for _, queueName := range targets {
		queue := b.queues[queueName]
		published, deadLettered, err := queue.publishDetailedLocked(msg)
		if err != nil {
			return receipts, err
		}
		receipts = append(receipts, PublishReceipt{
			Queue:        queueName,
			Message:      published,
			DeadLettered: deadLettered,
		})
	}
	return receipts, nil
}

func (b *Broker) routeLocked(exchange, routingKey string) []string {
	if exchange == "" {
		return nil
	}
	exchangeState, ok := b.exchanges[exchange]
	if !ok {
		return nil
	}
	bound := exchangeState.bindings[routingKey]
	if len(bound) == 0 {
		return nil
	}
	out := make([]string, 0, len(bound))
	seen := make(map[string]struct{}, len(bound))
	for _, queueName := range bound {
		if _, duplicate := seen[queueName]; duplicate {
			continue
		}
		seen[queueName] = struct{}{}
		out = append(out, queueName)
	}
	return out
}

// ConfirmDeadLetter commits a manually confirmed dead-letter transaction.
// Target messages become visible and the source message is deleted in the same
// broker critical section.
func (b *Broker) ConfirmDeadLetter(id string) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	txn, ok := b.pending[id]
	if !ok {
		return fmt.Errorf("%w: %s", ErrDeadLetterTxNotFound, id)
	}
	return b.commitDeadLetterLocked(txn)
}

// RollbackDeadLetter aborts a dead-letter transaction and restores the source
// message to the head of its source queue. This is the safe action when a
// target write cannot be confirmed.
func (b *Broker) RollbackDeadLetter(id string) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	txn, ok := b.pending[id]
	if !ok {
		return fmt.Errorf("%w: %s", ErrDeadLetterTxNotFound, id)
	}
	b.rollbackDeadLetterLocked(txn)
	return nil
}

// PendingDeadLetters returns all uncommitted dead-letter transactions.
func (b *Broker) PendingDeadLetters() []PendingDeadLetter {
	b.mu.Lock()
	defer b.mu.Unlock()
	out := make([]PendingDeadLetter, 0, len(b.pending))
	for _, txn := range b.pending {
		out = append(out, txn.pendingView())
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ID < out[j].ID })
	return out
}

func (b *Broker) nextTransactionID() string {
	b.txSeq++
	return fmt.Sprintf("dlx-%d", b.txSeq)
}

func (b *Broker) nextDeliveryTag() DeliveryTag {
	b.nextTag++
	return DeliveryTag(b.nextTag)
}
