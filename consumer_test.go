package jetstream

import (
	"context"
	"errors"
	"sync/atomic"
	"testing"
	"time"
)

func newTestConsumer(t *testing.T, cfg ConsumerConfig, subjects ...string) (*Stream, *Consumer, *FakeClock) {
	t.Helper()
	stream, clock := newTestStream(t, StreamConfig{Subjects: subjects})
	consumer, err := NewConsumer(stream, cfg)
	if err != nil {
		t.Fatalf("NewConsumer: %v", err)
	}
	return stream, consumer, clock
}

func pullOne(t *testing.T, consumer *Consumer) *Message {
	t.Helper()
	messages, err := consumer.PullNow(PullRequest{Batch: 1})
	if err != nil {
		t.Fatalf("PullNow: %v", err)
	}
	if len(messages) != 1 {
		t.Fatalf("PullNow returned %d messages, want 1", len(messages))
	}
	return messages[0]
}

func TestAckExplicitAndMaxAckPending(t *testing.T) {
	t.Parallel()
	stream, consumer, _ := newTestConsumer(t, ConsumerConfig{
		AckWait:       time.Minute,
		MaxAckPending: 2,
	})
	for i := 0; i < 3; i++ {
		mustAdd(t, stream, "events.one", byte('a'+i))
	}

	messages, err := consumer.PullNow(PullRequest{Batch: 3})
	if err != nil {
		t.Fatal(err)
	}
	if len(messages) != 2 {
		t.Fatalf("first pull returned %d messages, want MaxAckPending=2", len(messages))
	}
	if got := consumer.InFlight(); len(got) != 2 {
		t.Fatalf("in-flight = %v, want 2 entries", got)
	}
	empty, err := consumer.PullNow(PullRequest{Batch: 1})
	if err != nil {
		t.Fatal(err)
	}
	if len(empty) != 0 {
		t.Fatalf("pull at full credit returned %d messages", len(empty))
	}

	if err := messages[0].Ack(); err != nil {
		t.Fatal(err)
	}
	if err := messages[0].Ack(); !errors.Is(err, ErrAckNotFound) {
		t.Fatalf("duplicate ack error = %v, want ErrAckNotFound", err)
	}
	next, err := consumer.PullNow(PullRequest{Batch: 1})
	if err != nil {
		t.Fatal(err)
	}
	if len(next) != 1 || next[0].StreamSequence != 3 {
		t.Fatalf("next pull = %+v, want stream sequence 3", next)
	}
	if next[0].ConsumerSeq != 3 {
		t.Fatalf("consumer sequence = %d, want 3", next[0].ConsumerSeq)
	}
	if seq, ok := consumer.Mapping(3); !ok || seq != 3 {
		t.Fatalf("Mapping(3) = (%d,%v), want (3,true)", seq, ok)
	}
}

func TestAckAllReleasesWindow(t *testing.T) {
	t.Parallel()
	stream, consumer, _ := newTestConsumer(t, ConsumerConfig{
		AckWait:       time.Minute,
		MaxAckPending: 3,
	})
	for i := 0; i < 3; i++ {
		mustAdd(t, stream, "events.one", byte('a'+i))
	}
	messages, err := consumer.PullNow(PullRequest{Batch: 3})
	if err != nil {
		t.Fatal(err)
	}
	if len(messages) != 3 {
		t.Fatalf("pull returned %d messages, want 3", len(messages))
	}
	if err := messages[1].AckUpTo(); err != nil {
		t.Fatal(err)
	}
	info := consumer.Info()
	if info.NumAckPending != 1 {
		t.Fatalf("AckUpTo released %d slots, want 2 (one remains)", 3-info.NumAckPending)
	}
	if err := messages[2].Ack(); err != nil {
		t.Fatal(err)
	}
	if info = consumer.Info(); info.NumAckPending != 0 {
		t.Fatalf("ack pending = %d, want 0", info.NumAckPending)
	}

	for i := 0; i < 2; i++ {
		mustAdd(t, stream, "events.one", byte('x'+i))
	}
	next, err := consumer.PullNow(PullRequest{Batch: 2})
	if err != nil {
		t.Fatal(err)
	}
	if len(next) != 2 {
		t.Fatalf("pull after AckAll window release returned %d messages, want 2", len(next))
	}
}

func TestAckAllPolicy(t *testing.T) {
	t.Parallel()
	stream, consumer, _ := newTestConsumer(t, ConsumerConfig{
		AckPolicy: AckAll,
		AckWait:   time.Minute,
	})
	for i := 0; i < 3; i++ {
		mustAdd(t, stream, "events.one", byte('a'+i))
	}
	messages, err := consumer.PullNow(PullRequest{Batch: 3})
	if err != nil {
		t.Fatal(err)
	}
	if err := messages[1].Ack(); err != nil {
		t.Fatal(err)
	}
	if got := consumer.InFlight(); len(got) != 1 || got[0] != 3 {
		t.Fatalf("in-flight after AckAll = %v, want [3]", got)
	}
}

func TestAckUpToCancelsLowerRetry(t *testing.T) {
	t.Parallel()
	stream, consumer, clock := newTestConsumer(t, ConsumerConfig{
		AckWait:       time.Minute,
		MaxAckPending: 2,
	})
	mustAdd(t, stream, "events.one", 'a')
	mustAdd(t, stream, "events.two", 'b')
	messages, err := consumer.PullNow(PullRequest{Batch: 2})
	if err != nil {
		t.Fatal(err)
	}
	if err := messages[0].Nak(time.Second); err != nil {
		t.Fatal(err)
	}
	if err := messages[1].AckUpTo(); err != nil {
		t.Fatal(err)
	}
	clock.Advance(2 * time.Second)
	consumer.Tick()
	if messages, _ := consumer.PullNow(PullRequest{Batch: 2}); len(messages) != 0 {
		t.Fatalf("AckUpTo left a lower retry active: %+v", messages)
	}
}

func TestMaxAckPendingBlocksPullUntilAck(t *testing.T) {
	t.Parallel()
	stream, consumer, _ := newTestConsumer(t, ConsumerConfig{
		Name:          "credit-wait",
		AckWait:       time.Minute,
		MaxAckPending: 1,
	})
	mustAdd(t, stream, "events.one", 'a')
	mustAdd(t, stream, "events.two", 'b')
	first := pullOne(t, consumer)

	result := make(chan []*Message, 1)
	go func() {
		messages, _ := consumer.Pull(PullRequest{Batch: 1, Expires: time.Hour})
		result <- messages
	}()
	waitForWaiting(t, consumer)
	if err := first.Ack(); err != nil {
		t.Fatal(err)
	}
	select {
	case messages := <-result:
		if len(messages) != 1 || messages[0].StreamSequence != 2 {
			t.Fatalf("pull after slot release = %+v", messages)
		}
	case <-time.After(time.Second):
		t.Fatal("blocked pull did not resume after ack released MaxAckPending credit")
	}
}

func TestAckProgressResetsWaitWithoutRedelivery(t *testing.T) {
	t.Parallel()
	stream, consumer, clock := newTestConsumer(t, ConsumerConfig{AckWait: 10 * time.Second})
	mustAdd(t, stream, "events.one", 'a')
	first := pullOne(t, consumer)
	if first.NumDelivered != 1 {
		t.Fatalf("initial NumDelivered = %d, want 1", first.NumDelivered)
	}

	clock.Advance(9 * time.Second)
	if err := first.InProgress(); err != nil {
		t.Fatal(err)
	}
	clock.Advance(9 * time.Second)
	consumer.Tick()
	if messages, _ := consumer.PullNow(PullRequest{Batch: 1}); len(messages) != 0 {
		t.Fatalf("message was redelivered before renewed AckWait: %+v", messages)
	}
	if info := consumer.Info(); info.NumRedelivered != 0 {
		t.Fatalf("AckProgress scheduled a redelivery: %+v", info)
	}

	clock.Advance(time.Second)
	consumer.Tick()
	second := pullOne(t, consumer)
	if second.StreamSequence != first.StreamSequence {
		t.Fatalf("redelivery stream sequence = %d, want %d", second.StreamSequence, first.StreamSequence)
	}
	if second.NumDelivered != 2 {
		t.Fatalf("redelivery NumDelivered = %d, want 2", second.NumDelivered)
	}
	if second.ConsumerSeq != first.ConsumerSeq+1 {
		t.Fatalf("redelivery consumer sequence = %d, want %d", second.ConsumerSeq, first.ConsumerSeq+1)
	}
}

func TestBackOffSchedule(t *testing.T) {
	t.Parallel()
	stream, consumer, clock := newTestConsumer(t, ConsumerConfig{
		AckWait: 100 * time.Millisecond,
		BackOff: []time.Duration{2 * time.Second, 5 * time.Second},
	})
	mustAdd(t, stream, "events.one", 'a')
	first := pullOne(t, consumer)

	clock.Advance(1999 * time.Millisecond)
	if messages, _ := consumer.PullNow(PullRequest{Batch: 1}); len(messages) != 0 {
		t.Fatal("first retry happened before BackOff[0]")
	}
	clock.Advance(time.Millisecond)
	second := pullOne(t, consumer)
	if second.StreamSequence != first.StreamSequence || second.NumDelivered != 2 {
		t.Fatalf("first retry = seq %d delivered %d", second.StreamSequence, second.NumDelivered)
	}
	if err := second.Nak(); err != nil {
		t.Fatal(err)
	}
	clock.Advance(4999 * time.Millisecond)
	if messages, _ := consumer.PullNow(PullRequest{Batch: 1}); len(messages) != 0 {
		t.Fatal("second retry happened before BackOff[1]")
	}
	clock.Advance(time.Millisecond)
	third := pullOne(t, consumer)
	if third.StreamSequence != first.StreamSequence || third.NumDelivered != 3 {
		t.Fatalf("second retry = seq %d delivered %d", third.StreamSequence, third.NumDelivered)
	}
}

func TestExplicitNakDelayOverridesBackOff(t *testing.T) {
	t.Parallel()
	stream, consumer, clock := newTestConsumer(t, ConsumerConfig{
		BackOff: []time.Duration{time.Hour},
	})
	mustAdd(t, stream, "events.one", 'a')
	first := pullOne(t, consumer)
	if err := first.Nak(750 * time.Millisecond); err != nil {
		t.Fatal(err)
	}
	clock.Advance(750 * time.Millisecond)
	second := pullOne(t, consumer)
	if second.NumDelivered != 2 {
		t.Fatalf("explicit Nak delay produced NumDelivered=%d", second.NumDelivered)
	}
}

func TestMaxDeliverTerminatesAndAdvisory(t *testing.T) {
	t.Parallel()
	stream, consumer, clock := newTestConsumer(t, ConsumerConfig{
		AckWait:    time.Second,
		MaxDeliver: 2,
	})
	mustAdd(t, stream, "events.one", 'a')
	first := pullOne(t, consumer)
	if first.NumDelivered != 1 {
		t.Fatal("initial delivery count")
	}

	clock.Advance(time.Second)
	consumer.Tick()
	second := pullOne(t, consumer)
	if second.NumDelivered != 2 {
		t.Fatalf("second delivery count = %d", second.NumDelivered)
	}
	if err := second.Nak(); err != nil {
		t.Fatal(err)
	}
	advisory := <-consumer.Advisories()
	if advisory.Type != AdvisoryMaxDeliveries {
		t.Fatalf("advisory type = %q, want %q", advisory.Type, AdvisoryMaxDeliveries)
	}
	if advisory.Deliveries != 2 || advisory.StreamSequence != first.StreamSequence {
		t.Fatalf("unexpected MaxDeliveries advisory: %+v", advisory)
	}
	if info := consumer.Info(); info.NumAckPending != 0 || info.NumRedelivered != 0 {
		t.Fatalf("message remained tracked after MaxDeliver: %+v", info)
	}
	if messages, _ := consumer.PullNow(PullRequest{Batch: 1}); len(messages) != 0 {
		t.Fatalf("message was redelivered after MaxDeliver: %+v", messages)
	}
}

func TestMaxDeliverOnAckWaitExpiry(t *testing.T) {
	t.Parallel()
	stream, consumer, clock := newTestConsumer(t, ConsumerConfig{
		Name:       "max-wait",
		AckWait:    time.Second,
		MaxDeliver: 1,
	})
	mustAdd(t, stream, "events.one", 'a')
	_ = pullOne(t, consumer)
	clock.Advance(time.Second)
	consumer.Tick()
	advisory := <-consumer.Advisories()
	if advisory.Type != AdvisoryMaxDeliveries || advisory.Deliveries != 1 {
		t.Fatalf("unexpected timeout MaxDeliveries advisory: %+v", advisory)
	}
	if info := consumer.Info(); info.NumAckPending != 0 || info.NumRedelivered != 0 {
		t.Fatalf("expired MaxDeliver message remained tracked: %+v", info)
	}
}

func TestTermAdvisoryAndSlotRelease(t *testing.T) {
	t.Parallel()
	stream, consumer, _ := newTestConsumer(t, ConsumerConfig{
		AckWait:       time.Minute,
		MaxAckPending: 1,
	})
	mustAdd(t, stream, "events.one", 'a')
	mustAdd(t, stream, "events.two", 'b')
	first := pullOne(t, consumer)
	if err := first.Term(); err != nil {
		t.Fatal(err)
	}
	advisory := <-consumer.Advisories()
	if advisory.Type != AdvisoryTerminated {
		t.Fatalf("advisory type = %q", advisory.Type)
	}
	second := pullOne(t, consumer)
	if second.StreamSequence != 2 {
		t.Fatalf("slot was not released; next stream sequence = %d", second.StreamSequence)
	}
}

func TestDeliverPolicies(t *testing.T) {
	t.Parallel()
	stream, clock := newTestStream(t, StreamConfig{})

	subjects := []string{"a.one", "b.one", "a.one", "b.one"}
	for i, subject := range subjects {
		mustAdd(t, stream, subject, byte('1'+i))
		clock.Advance(time.Second)
	}

	tests := []struct {
		name string
		cfg  ConsumerConfig
		want []uint64
	}{
		{"all", ConsumerConfig{Name: "all", AckPolicy: AckNone}, []uint64{1, 2, 3, 4}},
		{"last", ConsumerConfig{Name: "last", AckPolicy: AckNone, DeliverPolicy: DeliverLast}, []uint64{4}},
		{"last-per-subject", ConsumerConfig{Name: "lps", AckPolicy: AckNone, DeliverPolicy: DeliverLastPerSubject}, []uint64{3, 4}},
		{"by-sequence", ConsumerConfig{Name: "seq", AckPolicy: AckNone, DeliverPolicy: DeliverByStartSequence, OptStartSeq: 3}, []uint64{3, 4}},
		{"by-time", ConsumerConfig{Name: "time", AckPolicy: AckNone, DeliverPolicy: DeliverByStartTime, OptStartTime: testClockTime().Add(2 * time.Second)}, []uint64{3, 4}},
	}
	for _, test := range tests {
		consumer, err := NewConsumer(stream, test.cfg)
		if err != nil {
			t.Fatalf("%s: %v", test.name, err)
		}
		messages, err := consumer.PullNow(PullRequest{Batch: 10})
		if err != nil {
			t.Fatalf("%s: %v", test.name, err)
		}
		var got []uint64
		for _, msg := range messages {
			got = append(got, msg.StreamSequence)
		}
		if !equalUint64s(got, test.want) {
			t.Errorf("%s sequences = %v, want %v", test.name, got, test.want)
		}
		for index, msg := range messages {
			if msg.ConsumerSeq != uint64(index+1) {
				t.Errorf("%s consumer sequence %d = %d", test.name, index, msg.ConsumerSeq)
			}
		}
	}

	filtered, err := NewConsumer(stream, ConsumerConfig{
		Name:          "filtered",
		AckPolicy:     AckNone,
		FilterSubject: "a.*",
	})
	if err != nil {
		t.Fatal(err)
	}
	messages, _ := filtered.PullNow(PullRequest{Batch: 10})
	if len(messages) != 2 || messages[0].StreamSequence != 1 || messages[1].StreamSequence != 3 {
		t.Fatalf("filtered pull = %+v", messages)
	}
}

func testClockTime() time.Time {
	return testClock().Now()
}

func equalUint64s(a, b []uint64) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func TestOrderedGapHealing(t *testing.T) {
	t.Parallel()
	stream, consumer, _ := newTestConsumer(t, ConsumerConfig{
		Name:       "ordered",
		AckWait:    time.Minute,
		Ordered:    true,
		AckPolicy:  AckExplicit,
		MaxDeliver: 10,
	})
	for i := 0; i < 6; i++ {
		mustAdd(t, stream, "events.one", byte('a'+i))
	}

	var delivered []*Message
	for i := 0; i < 2; i++ {
		msg := pullOne(t, consumer)
		delivered = append(delivered, msg)
		if err := msg.Ack(); err != nil {
			t.Fatal(err)
		}
	}
	if !stream.Delete(3) {
		t.Fatal("failed to create stream sequence gap")
	}
	msg := pullOne(t, consumer)
	delivered = append(delivered, msg)
	if err := msg.Ack(); err != nil {
		t.Fatal(err)
	}
	if msg.StreamSequence != 4 || msg.ConsumerSeq != 3 {
		t.Fatalf("after deletion got stream=%d consumer=%d, want 4/3", msg.StreamSequence, msg.ConsumerSeq)
	}

	stream.TruncateBefore(6)
	msg = pullOne(t, consumer)
	delivered = append(delivered, msg)
	if err := msg.Ack(); err != nil {
		t.Fatal(err)
	}
	if msg.StreamSequence != 6 || msg.ConsumerSeq != 4 {
		t.Fatalf("after truncation got stream=%d consumer=%d, want 6/4", msg.StreamSequence, msg.ConsumerSeq)
	}

	wantStream := []uint64{1, 2, 4, 6}
	for i, msg := range delivered {
		if msg.ConsumerSeq != uint64(i+1) {
			t.Errorf("consumer sequence[%d] = %d, want %d", i, msg.ConsumerSeq, i+1)
		}
		if msg.StreamSequence != wantStream[i] {
			t.Errorf("stream sequence[%d] = %d, want %d", i, msg.StreamSequence, wantStream[i])
		}
		if mapped, ok := consumer.Mapping(uint64(i + 1)); !ok || mapped != wantStream[i] {
			t.Errorf("Mapping(%d) = (%d,%v)", i+1, mapped, ok)
		}
	}
	if messages, _ := consumer.PullNow(PullRequest{Batch: 1}); len(messages) != 0 {
		t.Fatalf("ordered consumer delivered an extra message: %+v", messages)
	}

	repaired, err := consumer.CheckConsumerSequence(99)
	if err != nil {
		t.Fatal(err)
	}
	if !repaired {
		t.Fatal("ordered consumer did not report an observed consumer sequence gap")
	}
	if info := consumer.Info(); info.NextConsumerSeq != 5 {
		t.Fatalf("NextConsumerSeq after repair = %d, want 5", info.NextConsumerSeq)
	}
}

func TestOrderedConsumerNeverHasMoreThanOneInFlight(t *testing.T) {
	t.Parallel()
	stream, consumer, _ := newTestConsumer(t, ConsumerConfig{
		Name:    "ordered",
		AckWait: time.Minute,
		Ordered: true,
	})
	for i := 0; i < 3; i++ {
		mustAdd(t, stream, "events.one", byte('a'+i))
	}
	first := pullOne(t, consumer)
	if messages, _ := consumer.PullNow(PullRequest{Batch: 5}); len(messages) != 0 {
		t.Fatalf("ordered consumer returned %d additional messages while one was in flight", len(messages))
	}
	if err := first.Ack(); err != nil {
		t.Fatal(err)
	}
	second := pullOne(t, consumer)
	if second.StreamSequence != 2 {
		t.Fatalf("next ordered delivery stream sequence = %d, want 2", second.StreamSequence)
	}
}

func TestOrderedByStartSequenceDoesNotRewind(t *testing.T) {
	t.Parallel()
	stream, consumer, _ := newTestConsumer(t, ConsumerConfig{
		Name:          "ordered-future",
		AckWait:       time.Minute,
		Ordered:       true,
		DeliverPolicy: DeliverByStartSequence,
		OptStartSeq:   3,
	})
	mustAdd(t, stream, "events.one", 'a')
	mustAdd(t, stream, "events.one", 'b')
	if messages, _ := consumer.PullNow(PullRequest{Batch: 1}); len(messages) != 0 {
		t.Fatalf("ordered consumer rewound before OptStartSeq: %+v", messages)
	}
	mustAdd(t, stream, "events.one", 'c')
	msg := pullOne(t, consumer)
	if msg.StreamSequence != 3 {
		t.Fatalf("delivered stream sequence %d, want 3", msg.StreamSequence)
	}
}

func TestPullBatchMaxBytesAndExpires(t *testing.T) {
	t.Parallel()
	stream, _ := newTestStream(t, StreamConfig{})
	for i := 0; i < 3; i++ {
		mustAdd(t, stream, "events.one", make([]byte, 10)...)
	}
	consumer, err := NewConsumer(stream, ConsumerConfig{Name: "pull", AckPolicy: AckNone})
	if err != nil {
		t.Fatal(err)
	}
	batch, err := consumer.PullNow(PullRequest{Batch: 2})
	if err != nil {
		t.Fatal(err)
	}
	if len(batch) != 2 {
		t.Fatalf("batch pull returned %d messages, want 2", len(batch))
	}
	limited, err := consumer.PullNow(PullRequest{Batch: 3, MaxBytes: 15})
	if err != nil {
		t.Fatal(err)
	}
	if len(limited) != 1 {
		t.Fatalf("MaxBytes pull returned %d messages, want 1", len(limited))
	}
}

func TestPullExpiresWithFakeClock(t *testing.T) {
	t.Parallel()
	_, consumer, clock := newTestConsumer(t, ConsumerConfig{Name: "waiting"})
	result := make(chan []*Message, 1)
	errs := make(chan error, 1)
	go func() {
		messages, err := consumer.Pull(PullRequest{Batch: 1, Expires: 20 * time.Millisecond})
		errs <- err
		result <- messages
	}()
	waitForWaiting(t, consumer)
	clock.Advance(20 * time.Millisecond)
	if err := <-errs; err != nil {
		t.Fatal(err)
	}
	if messages := <-result; len(messages) != 0 {
		t.Fatalf("expired pull returned %d messages", len(messages))
	}
}

func TestPullWakeOnPublish(t *testing.T) {
	t.Parallel()
	stream, consumer, _ := newTestConsumer(t, ConsumerConfig{Name: "waking"})
	result := make(chan []*Message, 1)
	go func() {
		messages, _ := consumer.Pull(PullRequest{Batch: 1, Expires: time.Hour})
		result <- messages
	}()
	waitForWaiting(t, consumer)
	mustAdd(t, stream, "events.one", 'a')
	select {
	case messages := <-result:
		if len(messages) != 1 || messages[0].StreamSequence != 1 {
			t.Fatalf("woken pull = %+v", messages)
		}
	case <-time.After(time.Second):
		t.Fatal("pull did not wake after publish")
	}
}

func waitForWaiting(t *testing.T, consumer *Consumer) {
	t.Helper()
	deadline := time.Now().Add(time.Second)
	for time.Now().Before(deadline) {
		if consumer.Info().NumWaiting == 1 {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatal("pull did not enter waiting state")
}

func TestPullContextCancellation(t *testing.T) {
	t.Parallel()
	_, consumer, _ := newTestConsumer(t, ConsumerConfig{Name: "cancel"})
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	_, err := consumer.Fetch(ctx, PullRequest{Batch: 1, Expires: time.Hour})
	if !errors.Is(err, context.Canceled) {
		t.Fatalf("Fetch error = %v, want context.Canceled", err)
	}
}

func TestConcurrentPublishersAndPullers(t *testing.T) {
	stream, _ := newTestStream(t, StreamConfig{})
	consumer, err := NewConsumer(stream, ConsumerConfig{
		Name:      "concurrent",
		AckPolicy: AckNone,
	})
	if err != nil {
		t.Fatal(err)
	}
	const count = 100
	var published atomic.Int64
	done := make(chan struct{})
	go func() {
		for i := 0; i < count; i++ {
			if _, err := stream.Add("events.one", []byte{byte(i)}); err == nil {
				published.Add(1)
			}
		}
		close(done)
	}()
	var delivered int
	for delivered < count {
		messages, err := consumer.Pull(PullRequest{Batch: 10, Expires: time.Second})
		if err != nil {
			t.Fatal(err)
		}
		delivered += len(messages)
		if len(messages) == 0 {
			<-done
		}
	}
	<-done
	if int64(delivered) != published.Load() {
		t.Fatalf("delivered %d of %d messages", delivered, published.Load())
	}
}
