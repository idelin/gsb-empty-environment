package quorum

import (
	"errors"
	"sync"
	"testing"
	"time"
)

func mustDeclare(t *testing.T, broker *Broker, cfg QueueConfig) *Queue {
	t.Helper()
	queue, err := broker.DeclareQueue(cfg)
	if err != nil {
		t.Fatalf("declare queue %q: %v", cfg.Name, err)
	}
	return queue
}

func mustExchange(t *testing.T, broker *Broker, name string) {
	t.Helper()
	if err := broker.DeclareExchange(name); err != nil {
		t.Fatalf("declare exchange %q: %v", name, err)
	}
}

func mustBind(t *testing.T, broker *Broker, exchange, key, queue string) {
	t.Helper()
	if err := broker.Bind(exchange, key, queue); err != nil {
		t.Fatalf("bind %s/%s -> %s: %v", exchange, key, queue, err)
	}
}

func mustRegister(t *testing.T, queue *Queue, cfg ConsumerConfig) ConsumerInfo {
	t.Helper()
	info, err := queue.RegisterConsumer(cfg)
	if err != nil {
		t.Fatalf("register consumer %q: %v", cfg.ID, err)
	}
	return info
}

func mustPublish(t *testing.T, queue *Queue, body string) Message {
	t.Helper()
	msg, err := queue.Publish(Message{Body: []byte(body)})
	if err != nil {
		t.Fatalf("publish to %s: %v", queue.Name(), err)
	}
	return msg
}

func messageBodies(messages []Message) []string {
	out := make([]string, 0, len(messages))
	for _, msg := range messages {
		out = append(out, string(msg.Body))
	}
	return out
}

func deliveryBodies(deliveries []Delivery) []string {
	out := make([]string, 0, len(deliveries))
	for _, delivery := range deliveries {
		out = append(out, string(delivery.Message.Body))
	}
	return out
}

func assertBodies(t *testing.T, got []string, want ...string) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("body count = %d (%v), want %d (%v)", len(got), got, len(want), want)
	}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("body[%d] = %q, want %q (all: %v)", i, got[i], want[i], got)
		}
	}
}

func TestSACFailoverRequeuesInFlightAtHead(t *testing.T) {
	broker := NewBroker()
	queue := mustDeclare(t, broker, QueueConfig{
		Name:          "sac",
		SAC:           true,
		DeliveryLimit: 10,
	})
	mustRegister(t, queue, ConsumerConfig{ID: "low", Priority: 1, Prefetch: 10})
	mustRegister(t, queue, ConsumerConfig{ID: "high", Priority: 5, Prefetch: 10})

	if active, ok := queue.ActiveConsumer(); !ok || active != "high" {
		t.Fatalf("active consumer = %q, %v; want high", active, ok)
	}
	for _, body := range []string{"one", "two", "three"} {
		mustPublish(t, queue, body)
	}
	first := queue.Dispatch()
	if len(first) != 3 {
		t.Fatalf("SAC dispatched %d messages, want 3", len(first))
	}
	for _, delivery := range first {
		if delivery.ConsumerID != "high" {
			t.Fatalf("delivery went to %q, want high", delivery.ConsumerID)
		}
	}

	rollback, err := queue.DisconnectConsumer("high")
	if err != nil {
		t.Fatalf("disconnect high: %v", err)
	}
	assertBodies(t, messageBodies(rollback.Requeued), "one", "two", "three")
	for _, msg := range rollback.Requeued {
		if msg.DeliveryCount != 1 {
			t.Fatalf("requeued delivery_count = %d, want 1", msg.DeliveryCount)
		}
	}
	if active, ok := queue.ActiveConsumer(); !ok || active != "low" {
		t.Fatalf("active consumer after failover = %q, %v; want low", active, ok)
	}
	assertBodies(t, messageBodies(queue.ReadyMessages()), "one", "two", "three")

	second := queue.Dispatch()
	if len(second) != 3 {
		t.Fatalf("new active dispatched %d messages, want 3", len(second))
	}
	for _, delivery := range second {
		if delivery.ConsumerID != "low" {
			t.Fatalf("delivery went to %q, want low", delivery.ConsumerID)
		}
	}
	if _, err := queue.Ack("low", second[len(second)-1].Tag, true); err != nil {
		t.Fatalf("ack all after failover: %v", err)
	}
	if queue.Length() != 0 || len(queue.InFlightDeliveries()) != 0 {
		t.Fatalf("queue not empty after ack: ready=%d inflight=%d", queue.Length(), len(queue.InFlightDeliveries()))
	}
}

func TestSACPrefetchDoesNotSpillToOtherConsumers(t *testing.T) {
	queue, err := NewQueue(QueueConfig{Name: "sac-prefetch", SAC: true, DeliveryLimit: 5})
	if err != nil {
		t.Fatal(err)
	}
	mustRegister(t, queue, ConsumerConfig{ID: "active", Priority: 10, Prefetch: 2})
	mustRegister(t, queue, ConsumerConfig{ID: "standby", Priority: 1, Prefetch: 10})
	for _, body := range []string{"1", "2", "3", "4"} {
		mustPublish(t, queue, body)
	}
	deliveries := queue.Dispatch()
	if len(deliveries) != 2 {
		t.Fatalf("SAC prefetch dispatched %d, want 2", len(deliveries))
	}
	for _, delivery := range deliveries {
		if delivery.ConsumerID != "active" {
			t.Fatalf("SAC message leaked to %q", delivery.ConsumerID)
		}
	}
	if active, _ := queue.ActiveConsumer(); active != "active" {
		t.Fatalf("active = %q, want active", active)
	}
}

func TestDisconnectDeadLettersOnlyMessagesOverLimit(t *testing.T) {
	broker := NewBroker()
	mustExchange(t, broker, "disconnect-dlx")
	dlq := mustDeclare(t, broker, QueueConfig{Name: "disconnect-dlq"})
	queue := mustDeclare(t, broker, QueueConfig{
		Name:                 "disconnect",
		DeliveryLimit:        1,
		DeadLetterExchange:   "disconnect-dlx",
		DeadLetterRoutingKey: "dead",
	})
	mustBind(t, broker, "disconnect-dlx", "dead", "disconnect-dlq")
	mustRegister(t, queue, ConsumerConfig{ID: "c", Prefetch: 2})

	mustPublish(t, queue, "retried-once")
	deliveries := queue.DispatchN(1)
	if _, err := queue.Nack("c", deliveries[0].Tag, false, true); err != nil {
		t.Fatalf("first nack: %v", err)
	}
	mustPublish(t, queue, "fresh")
	deliveries = queue.Dispatch()
	if len(deliveries) != 2 {
		t.Fatalf("dispatch = %d, want 2", len(deliveries))
	}

	rollback, err := queue.DisconnectConsumer("c")
	if err != nil {
		t.Fatalf("disconnect: %v", err)
	}
	if len(rollback.DeadLettered) != 1 || rollback.DeadLettered[0].Reason != ReasonDeliveryLimit {
		t.Fatalf("dead letters = %+v, want one delivery_limit", rollback.DeadLettered)
	}
	assertBodies(t, messageBodies(rollback.Requeued), "fresh")
	if rollback.Requeued[0].DeliveryCount != 1 {
		t.Fatalf("requeued count = %d, want 1", rollback.Requeued[0].DeliveryCount)
	}
	assertBodies(t, messageBodies(queue.ReadyMessages()), "fresh")
	if dlq.Length() != 1 || string(dlq.ReadyMessages()[0].Body) != "retried-once" {
		t.Fatalf("dead letter target = %v", messageBodies(dlq.ReadyMessages()))
	}
}

func TestDeliveryLimitIsStrictlyGreaterThan(t *testing.T) {
	queue, err := NewQueue(QueueConfig{Name: "limit", DeliveryLimit: 2})
	if err != nil {
		t.Fatal(err)
	}
	mustRegister(t, queue, ConsumerConfig{ID: "c", Prefetch: 10})
	mustPublish(t, queue, "retry")

	for attempt := 1; attempt <= 2; attempt++ {
		deliveries := queue.Dispatch()
		if len(deliveries) != 1 {
			t.Fatalf("attempt %d dispatched %d, want 1", attempt, len(deliveries))
		}
		if deliveries[0].Message.DeliveryCount != attempt-1 {
			t.Fatalf("attempt %d delivery_count = %d, want %d", attempt, deliveries[0].Message.DeliveryCount, attempt-1)
		}
		result, err := queue.Nack("c", deliveries[0].Tag, false, true)
		if err != nil {
			t.Fatalf("nack attempt %d: %v", attempt, err)
		}
		if len(result.Requeued) != 1 || len(result.DeadLettered) != 0 {
			t.Fatalf("attempt %d result = %+v, want requeue", attempt, result)
		}
		if result.Requeued[0].DeliveryCount != attempt {
			t.Fatalf("attempt %d requeued count = %d, want %d", attempt, result.Requeued[0].DeliveryCount, attempt)
		}
	}

	deliveries := queue.Dispatch()
	if len(deliveries) != 1 || deliveries[0].Message.DeliveryCount != 2 {
		t.Fatalf("final delivery = %+v, want delivery_count 2", deliveries)
	}
	result, err := queue.Nack("c", deliveries[0].Tag, false, true)
	if err != nil {
		t.Fatalf("final nack: %v", err)
	}
	if len(result.Requeued) != 0 || len(result.DeadLettered) != 1 {
		t.Fatalf("final result = %+v, want one dead letter", result)
	}
	receipt := result.DeadLettered[0]
	if receipt.Reason != ReasonDeliveryLimit || receipt.Message.DeliveryCount != 3 {
		t.Fatalf("receipt = %+v, want delivery_limit with count 3", receipt)
	}
	if !receipt.Dropped {
		t.Fatalf("unroutable delivery_limit receipt should be dropped")
	}
	if queue.Length() != 0 {
		t.Fatalf("ready length = %d, want 0", queue.Length())
	}
}

func TestRejectWithoutRequeueDoesNotIncrementRetryCount(t *testing.T) {
	queue, err := NewQueue(QueueConfig{Name: "reject", DeliveryLimit: 1})
	if err != nil {
		t.Fatal(err)
	}
	mustRegister(t, queue, ConsumerConfig{ID: "c", Prefetch: 1})
	mustPublish(t, queue, "direct-dlx")
	deliveries := queue.Dispatch()
	result, err := queue.Reject("c", deliveries[0].Tag, false)
	if err != nil {
		t.Fatalf("reject: %v", err)
	}
	if len(result.DeadLettered) != 1 {
		t.Fatalf("got %d dead letters, want 1", len(result.DeadLettered))
	}
	receipt := result.DeadLettered[0]
	if receipt.Reason != ReasonRejected {
		t.Fatalf("reason = %q, want rejected", receipt.Reason)
	}
	if receipt.Message.DeliveryCount != 0 {
		t.Fatalf("direct reject incremented delivery_count to %d", receipt.Message.DeliveryCount)
	}
}

func TestAckMultipleAndBatchNackOrdering(t *testing.T) {
	queue, err := NewQueue(QueueConfig{Name: "ack", DeliveryLimit: 10})
	if err != nil {
		t.Fatal(err)
	}
	mustRegister(t, queue, ConsumerConfig{ID: "c", Prefetch: 10})
	for _, body := range []string{"1", "2", "3", "4"} {
		mustPublish(t, queue, body)
	}
	deliveries := queue.Dispatch()
	if len(deliveries) != 4 {
		t.Fatalf("dispatched %d, want 4", len(deliveries))
	}

	result, err := queue.Nack("c", deliveries[2].Tag, true, true)
	if err != nil {
		t.Fatalf("batch nack: %v", err)
	}
	assertBodies(t, messageBodies(result.Requeued), "1", "2", "3")
	assertBodies(t, messageBodies(queue.ReadyMessages()), "1", "2", "3")
	if len(queue.InFlightDeliveries()) != 1 || string(queue.InFlightDeliveries()[0].Message.Body) != "4" {
		t.Fatalf("unselected delivery was not left in flight")
	}
	if _, err := queue.Ack("c", deliveries[3].Tag, false); err != nil {
		t.Fatalf("ack unselected delivery: %v", err)
	}

	deliveries = queue.Dispatch()
	if len(deliveries) != 3 {
		t.Fatalf("redispatch %d, want 3", len(deliveries))
	}
	acked, err := queue.Ack("c", deliveries[1].Tag, true)
	if err != nil {
		t.Fatalf("ack multiple: %v", err)
	}
	assertBodies(t, messageBodies(acked.Acked), "1", "2")
	if len(queue.InFlightDeliveries()) != 1 {
		t.Fatalf("inflight = %d, want 1", len(queue.InFlightDeliveries()))
	}
}

func TestPriorityAndRoundRobinScheduling(t *testing.T) {
	queue, err := NewQueue(QueueConfig{Name: "priority"})
	if err != nil {
		t.Fatal(err)
	}
	mustRegister(t, queue, ConsumerConfig{ID: "high-1", Priority: 10, Prefetch: 2})
	mustRegister(t, queue, ConsumerConfig{ID: "high-2", Priority: 10, Prefetch: 2})
	mustRegister(t, queue, ConsumerConfig{ID: "low", Priority: 1, Prefetch: 10})
	for _, body := range []string{"1", "2", "3", "4", "5", "6"} {
		mustPublish(t, queue, body)
	}

	first := queue.DispatchN(4)
	if len(first) != 4 {
		t.Fatalf("dispatched %d, want 4", len(first))
	}
	wantConsumers := []string{"high-1", "high-2", "high-1", "high-2"}
	for i, delivery := range first {
		if delivery.ConsumerID != wantConsumers[i] {
			t.Fatalf("delivery %d consumer = %q, want %q", i, delivery.ConsumerID, wantConsumers[i])
		}
	}
	if queue.Length() != 2 {
		t.Fatalf("ready = %d, want 2", queue.Length())
	}
	// High-priority prefetch is full, so the last two messages reach low.
	rest := queue.Dispatch()
	if len(rest) != 2 {
		t.Fatalf("low priority got %d, want 2", len(rest))
	}
	for _, delivery := range rest {
		if delivery.ConsumerID != "low" {
			t.Fatalf("delivery to %q, want low", delivery.ConsumerID)
		}
	}

	// A newly freed high-priority slot must win over the lower priority
	// consumer, even though low still has prefetch capacity.
	if _, err := queue.Ack("high-1", first[0].Tag, false); err != nil {
		t.Fatalf("ack high-1: %v", err)
	}
	mustPublish(t, queue, "7")
	next := queue.Dispatch()
	if len(next) != 1 || next[0].ConsumerID != "high-1" {
		t.Fatalf("post-ack delivery = %+v, want high-1", next)
	}
}

func TestXDeathMergeAndCycleBreak(t *testing.T) {
	broker := NewBroker()
	mustExchange(t, broker, "dlx")
	a := mustDeclare(t, broker, QueueConfig{
		Name:                 "A",
		DeliveryLimit:        10,
		DeadLetterExchange:   "dlx",
		DeadLetterRoutingKey: "to-b",
	})
	b := mustDeclare(t, broker, QueueConfig{
		Name:                 "B",
		DeliveryLimit:        10,
		DeadLetterExchange:   "dlx",
		DeadLetterRoutingKey: "to-a",
	})
	mustBind(t, broker, "dlx", "to-b", "B")
	mustBind(t, broker, "dlx", "to-a", "A")
	mustRegister(t, a, ConsumerConfig{ID: "a-consumer", Prefetch: 10})
	mustRegister(t, b, ConsumerConfig{ID: "b-consumer", Prefetch: 10})

	mustPublish(t, a, "loop")
	delivered := a.Dispatch()
	result, err := a.Reject("a-consumer", delivered[0].Tag, false)
	if err != nil {
		t.Fatalf("A reject: %v", err)
	}
	if len(result.DeadLettered) != 1 || result.DeadLettered[0].Dropped {
		t.Fatalf("A reject result = %+v, want routed dead letter", result)
	}
	bMessages := b.ReadyMessages()
	if len(bMessages) != 1 {
		t.Fatalf("B ready = %d, want 1", len(bMessages))
	}
	if len(bMessages[0].XDeath) != 1 || bMessages[0].XDeath[0].Queue != "A" ||
		bMessages[0].XDeath[0].Reason != ReasonRejected || bMessages[0].XDeath[0].Count != 1 {
		t.Fatalf("B x-death = %+v, want A/rejected/1", bMessages[0].XDeath)
	}

	// Reintroduce the same B message into A. The matching queue+reason entry
	// must be merged rather than appended again.
	if _, err := a.Publish(bMessages[0]); err != nil {
		t.Fatalf("republish to A: %v", err)
	}
	delivered = a.Dispatch()
	if len(delivered) != 1 {
		t.Fatalf("A redispatch = %d, want 1", len(delivered))
	}
	if _, err := a.Reject("a-consumer", delivered[0].Tag, false); err != nil {
		t.Fatalf("A second reject: %v", err)
	}
	bMessages = b.ReadyMessages()
	if len(bMessages) != 2 {
		t.Fatalf("B ready = %d, want 2", len(bMessages))
	}
	var merged *Death
	for i := range bMessages[1].XDeath {
		if bMessages[1].XDeath[i].Queue == "A" && bMessages[1].XDeath[i].Reason == ReasonRejected {
			merged = &bMessages[1].XDeath[i]
		}
	}
	if merged == nil || merged.Count != 2 {
		t.Fatalf("merged x-death = %+v, want A/rejected count 2", merged)
	}

	// B -> A is a cycle because A is already in x-death. Both B messages must
	// be dropped instead of returning to A.
	bDeliveries := b.Dispatch()
	if len(bDeliveries) != 2 {
		t.Fatalf("B dispatched %d, want 2", len(bDeliveries))
	}
	for _, delivery := range bDeliveries {
		rejected, err := b.Reject("b-consumer", delivery.Tag, false)
		if err != nil {
			t.Fatalf("B reject: %v", err)
		}
		if len(rejected.DeadLettered) != 1 || !rejected.DeadLettered[0].Dropped {
			t.Fatalf("cycle result = %+v, want dropped", rejected)
		}
	}
	if a.Length() != 0 || b.Length() != 0 {
		t.Fatalf("cycle not broken: A=%d B=%d", a.Length(), b.Length())
	}
}

func TestXDeathMergeUpdatesCountAndTime(t *testing.T) {
	first := time.Unix(100, 0).UTC()
	second := time.Unix(200, 0).UTC()
	deaths := mergeDeath(nil, Death{Queue: "A", Reason: ReasonRejected, Count: 1, Time: first})
	deaths = mergeDeath(deaths, Death{Queue: "A", Reason: ReasonRejected, Count: 1, Time: second})
	if len(deaths) != 1 {
		t.Fatalf("x-death entries = %d, want 1", len(deaths))
	}
	if deaths[0].Count != 2 || !deaths[0].Time.Equal(second) {
		t.Fatalf("merged x-death = %+v, want count 2 at %s", deaths[0], second)
	}
	message := Message{XDeath: deaths}
	message.XDeath = deaths
	message.Headers = Headers{xDeathHeader: deaths}
	cloned := cloneMessage(message)
	if header, ok := cloned.Headers[xDeathHeader].([]Death); !ok || len(header) != 1 || header[0].Count != 2 {
		t.Fatalf("cloned x-death header = %#v", cloned.Headers[xDeathHeader])
	}
}

func TestDropHeadNeverEvictsInFlightAndRejectPublish(t *testing.T) {
	broker := NewBroker()
	mustExchange(t, broker, "overflow-dlx")
	dlq := mustDeclare(t, broker, QueueConfig{Name: "overflow-dlq"})
	source := mustDeclare(t, broker, QueueConfig{
		Name:                 "overflow",
		MaxLength:            2,
		Overflow:             OverflowDropHead,
		DeadLetterExchange:   "overflow-dlx",
		DeadLetterRoutingKey: "dead",
	})
	mustBind(t, broker, "overflow-dlx", "dead", dlq.Name())
	mustRegister(t, source, ConsumerConfig{ID: "one-at-a-time", Prefetch: 1})

	mustPublish(t, source, "inflight")
	mustPublish(t, source, "ready-1")
	first := source.DispatchN(1)
	if len(first) != 1 || string(first[0].Message.Body) != "inflight" {
		t.Fatalf("first delivery = %+v", first)
	}
	mustPublish(t, source, "ready-2")
	if dlq.Length() != 0 {
		t.Fatalf("premature overflow dead letter")
	}
	mustPublish(t, source, "ready-3")
	assertBodies(t, messageBodies(source.ReadyMessages()), "ready-2", "ready-3")
	dead := dlq.ReadyMessages()
	if len(dead) != 1 || string(dead[0].Body) != "ready-1" {
		t.Fatalf("overflow dead letter = %v, want ready-1", messageBodies(dead))
	}
	if len(dead[0].XDeath) != 1 || dead[0].XDeath[0].Reason != ReasonMaxLength {
		t.Fatalf("overflow x-death = %+v, want maxlen", dead[0].XDeath)
	}
	if len(source.InFlightDeliveries()) != 1 {
		t.Fatalf("in-flight message was evicted")
	}
	if _, err := source.Ack("one-at-a-time", first[0].Tag, false); err != nil {
		t.Fatalf("ack in-flight after overflow: %v", err)
	}

	rejecting := mustDeclare(t, broker, QueueConfig{
		Name:      "reject-publish",
		MaxLength: 1,
		Overflow:  OverflowRejectPublish,
	})
	mustPublish(t, rejecting, "keep")
	if _, err := rejecting.Publish(Message{Body: []byte("reject")}); !errors.Is(err, ErrQueueFull) {
		t.Fatalf("publish over reject-publish limit err = %v, want ErrQueueFull", err)
	}
	if rejecting.Length() != 1 {
		t.Fatalf("reject-publish queue length = %d, want 1", rejecting.Length())
	}
}

func TestMaxLengthBytesCountsOnlyReadyMessages(t *testing.T) {
	broker := NewBroker()
	mustExchange(t, broker, "bytes-dlx")
	dlq := mustDeclare(t, broker, QueueConfig{Name: "bytes-dlq"})
	queue := mustDeclare(t, broker, QueueConfig{
		Name:                 "bytes",
		MaxLengthBytes:       10,
		Overflow:             OverflowDropHead,
		DeadLetterExchange:   "bytes-dlx",
		DeadLetterRoutingKey: "dead",
	})
	mustBind(t, broker, "bytes-dlx", "dead", "bytes-dlq")
	mustRegister(t, queue, ConsumerConfig{ID: "c", Prefetch: 1})

	first, err := queue.Publish(Message{Body: []byte("111111"), SizeBytes: 6})
	if err != nil {
		t.Fatal(err)
	}
	if deliveries := queue.DispatchN(1); len(deliveries) != 1 {
		t.Fatalf("dispatch = %d, want 1", len(deliveries))
	}
	if _, err := queue.Publish(Message{Body: []byte("222222"), SizeBytes: 6}); err != nil {
		t.Fatal(err)
	}
	if _, err := queue.Publish(Message{Body: []byte("333333"), SizeBytes: 6}); err != nil {
		t.Fatal(err)
	}
	if queue.Snapshot().ReadyBytes != 6 {
		t.Fatalf("ready bytes = %d, want 6", queue.Snapshot().ReadyBytes)
	}
	if len(queue.InFlightDeliveries()) != 1 || queue.InFlightDeliveries()[0].Message.ID != first.ID {
		t.Fatalf("in-flight message changed during byte overflow")
	}
	if dlq.Length() != 1 || string(dlq.ReadyMessages()[0].Body) != "222222" {
		t.Fatalf("byte overflow dead letter = %v, want 222222", messageBodies(dlq.ReadyMessages()))
	}
}

type fakeClock struct {
	mu  sync.Mutex
	now time.Time
}

func (clock *fakeClock) Now() time.Time {
	clock.mu.Lock()
	defer clock.mu.Unlock()
	return clock.now
}

func (clock *fakeClock) Advance(duration time.Duration) {
	clock.mu.Lock()
	clock.now = clock.now.Add(duration)
	clock.mu.Unlock()
}

func TestTTLExpiresOnlyReadyMessages(t *testing.T) {
	clock := &fakeClock{now: time.Unix(1_700_000_000, 0).UTC()}
	broker := NewBroker()
	mustExchange(t, broker, "ttl-dlx")
	dlq := mustDeclare(t, broker, QueueConfig{Name: "ttl-dlq"})
	queue := mustDeclare(t, broker, QueueConfig{
		Name:                 "ttl",
		MessageTTL:           time.Second,
		DeadLetterExchange:   "ttl-dlx",
		DeadLetterRoutingKey: "expired",
		Now:                  clock.Now,
	})
	mustBind(t, broker, "ttl-dlx", "expired", "ttl-dlq")
	mustRegister(t, queue, ConsumerConfig{ID: "c", Prefetch: 1})

	mustPublish(t, queue, "ready")
	clock.Advance(2 * time.Second)
	receipts := queue.Expire()
	if len(receipts) != 1 || receipts[0].Reason != ReasonExpired {
		t.Fatalf("expire receipts = %+v", receipts)
	}
	if queue.Length() != 0 || dlq.Length() != 1 {
		t.Fatalf("ttl state: ready=%d dlq=%d", queue.Length(), dlq.Length())
	}
	if dlq.ReadyMessages()[0].XDeath[0].Reason != ReasonExpired {
		t.Fatalf("ttl x-death = %+v", dlq.ReadyMessages()[0].XDeath)
	}

	mustPublish(t, queue, "inflight")
	if deliveries := queue.DispatchN(1); len(deliveries) != 1 {
		t.Fatalf("dispatch = %d, want 1", len(deliveries))
	}
	clock.Advance(5 * time.Second)
	if receipts := queue.Expire(); len(receipts) != 0 {
		t.Fatalf("in-flight message expired: %+v", receipts)
	}
	if len(queue.InFlightDeliveries()) != 1 {
		t.Fatalf("in-flight TTL message disappeared")
	}
}

func TestManualDeadLetterConfirmationRetainsSourceUntilCommit(t *testing.T) {
	broker := NewBroker()
	mustExchange(t, broker, "manual-dlx")
	dlq := mustDeclare(t, broker, QueueConfig{Name: "manual-dlq"})
	source := mustDeclare(t, broker, QueueConfig{
		Name:                   "manual-source",
		DeliveryLimit:          3,
		DeadLetterExchange:     "manual-dlx",
		DeadLetterRoutingKey:   "dead",
		DeadLetterConfirmation: DeadLetterConfirmManual,
	})
	mustBind(t, broker, "manual-dlx", "dead", "manual-dlq")
	mustRegister(t, source, ConsumerConfig{ID: "c", Prefetch: 1})
	mustPublish(t, source, "crash-window")
	deliveries := source.Dispatch()
	result, err := source.Reject("c", deliveries[0].Tag, false)
	if err != nil {
		t.Fatalf("reject: %v", err)
	}
	if len(result.DeadLettered) != 1 {
		t.Fatalf("dead letters = %d, want 1", len(result.DeadLettered))
	}
	receipt := result.DeadLettered[0]
	if receipt.ID == "" || receipt.Committed {
		t.Fatalf("receipt = %+v, want pending transaction", receipt)
	}
	if source.Length() != 0 || dlq.Length() != 0 {
		t.Fatalf("pre-confirm state source=%d target=%d", source.Length(), dlq.Length())
	}
	pending := broker.PendingDeadLetters()
	if len(pending) != 1 || pending[0].ID != receipt.ID {
		t.Fatalf("pending = %+v, want transaction %s", pending, receipt.ID)
	}

	if err := source.ConfirmDeadLetter(receipt.ID); err != nil {
		t.Fatalf("confirm: %v", err)
	}
	if source.Length() != 0 || dlq.Length() != 1 {
		t.Fatalf("post-confirm state source=%d target=%d", source.Length(), dlq.Length())
	}
	if len(broker.PendingDeadLetters()) != 0 {
		t.Fatalf("pending transaction not cleared")
	}
	if len(dlq.ReadyMessages()[0].XDeath) != 1 || dlq.ReadyMessages()[0].XDeath[0].Queue != "manual-source" {
		t.Fatalf("confirmed x-death = %+v", dlq.ReadyMessages()[0].XDeath)
	}
}

func TestDeadLetterCommitIsAtomicAcrossTargetsAndRollbackRestoresSource(t *testing.T) {
	broker := NewBroker()
	mustExchange(t, broker, "fan-dlx")
	targetA := mustDeclare(t, broker, QueueConfig{Name: "fan-a"})
	targetB := mustDeclare(t, broker, QueueConfig{Name: "fan-b"})
	source := mustDeclare(t, broker, QueueConfig{
		Name:                   "fan-source",
		DeadLetterExchange:     "fan-dlx",
		DeadLetterRoutingKey:   "fan",
		DeadLetterConfirmation: DeadLetterConfirmManual,
	})
	mustBind(t, broker, "fan-dlx", "fan", targetA.Name())
	mustBind(t, broker, "fan-dlx", "fan", targetB.Name())
	mustRegister(t, source, ConsumerConfig{ID: "c", Prefetch: 1})
	mustPublish(t, source, "fanout")
	deliveries := source.Dispatch()
	result, err := source.Reject("c", deliveries[0].Tag, false)
	if err != nil {
		t.Fatal(err)
	}
	receipt := result.DeadLettered[0]
	if targetA.Length() != 0 || targetB.Length() != 0 {
		t.Fatalf("targets visible before commit")
	}
	if err := broker.ConfirmDeadLetter(receipt.ID); err != nil {
		t.Fatalf("confirm fanout: %v", err)
	}
	if targetA.Length() != 1 || targetB.Length() != 1 || source.Length() != 0 {
		t.Fatalf("atomic fanout state src=%d a=%d b=%d", source.Length(), targetA.Length(), targetB.Length())
	}

	mustPublish(t, source, "rollback")
	deliveries = source.Dispatch()
	result, err = source.Reject("c", deliveries[0].Tag, false)
	if err != nil {
		t.Fatal(err)
	}
	receipt = result.DeadLettered[0]
	if err := source.RollbackDeadLetter(receipt.ID); err != nil {
		t.Fatalf("rollback: %v", err)
	}
	if source.Length() != 1 || targetA.Length() != 1 || targetB.Length() != 1 {
		t.Fatalf("rollback state src=%d a=%d b=%d", source.Length(), targetA.Length(), targetB.Length())
	}
	if deaths := source.ReadyMessages()[0].XDeath; len(deaths) != 0 {
		t.Fatalf("rollback left uncommitted x-death: %+v", deaths)
	}
	if len(broker.PendingDeadLetters()) != 0 {
		t.Fatalf("rollback left pending transactions")
	}
}
