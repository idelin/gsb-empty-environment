package txmsg

import (
	"context"
	"errors"
	"testing"
	"time"
)

func newTestConsumer(t *testing.T, store *MemoryStore, policy RetryPolicy) *Consumer {
	t.Helper()
	c, err := NewConsumer(ConsumerConfig{
		Store:      store,
		Topic:      testTopic,
		Partitions: 1,
		Policy:     policy,
		Clock:      NewFakeClock(time.Now()),
	})
	if err != nil {
		t.Fatalf("new consumer: %v", err)
	}
	t.Cleanup(c.Close)
	return c
}

func seedRecords(t *testing.T, store *MemoryStore, n int) {
	t.Helper()
	recs := make([]Record, n)
	for i := range recs {
		recs[i] = Record{
			Key:     []byte{byte(i)},
			Value:   []byte("msg-" + string(rune('a'+i))),
			Headers: []Header{{Key: "idx", Value: []byte{byte(i)}}},
		}
	}
	if _, err := store.Append(testTopic, 0, recs); err != nil {
		t.Fatal(err)
	}
}

func TestAckCommitsContiguousOffsets(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	seedRecords(t, store, 3)
	c := newTestConsumer(t, store, RetryPolicy{
		DelayLadder: []time.Duration{time.Second},
		MaxAttempts: 3,
	})

	d0 := mustPoll(t, c)
	d1 := mustPoll(t, c)
	d2 := mustPoll(t, c)
	if d0.Offset != 0 || d1.Offset != 1 || d2.Offset != 2 {
		t.Fatalf("unexpected offsets %d %d %d", d0.Offset, d1.Offset, d2.Offset)
	}

	if err := c.Ack(context.Background(), d1); err != nil {
		t.Fatal(err)
	}
	if off, _ := c.CommittedOffset(0); off != 0 {
		t.Fatalf("watermark stays at 0 while offset 0 pending, got %d", off)
	}
	if err := c.Ack(context.Background(), d0); err != nil {
		t.Fatal(err)
	}
	if off, _ := c.CommittedOffset(0); off != 2 {
		t.Fatalf("watermark should jump to 2, got %d", off)
	}
	if err := c.Ack(context.Background(), d2); err != nil {
		t.Fatal(err)
	}
	if off, _ := c.CommittedOffset(0); off != 3 {
		t.Fatalf("watermark should reach log end 3, got %d", off)
	}

	if d := mustPoll(t, c); d != nil {
		t.Fatalf("log exhausted, got %+v", d)
	}
	if err := c.Ack(context.Background(), d0); !errors.Is(err, ErrNotInFlight) {
		t.Fatalf("double ack should fail, got %v", err)
	}
}

func mustPoll(t *testing.T, c *Consumer) *Delivery {
	t.Helper()
	d, err := c.Poll(context.Background())
	if err != nil {
		t.Fatalf("poll: %v", err)
	}
	return d
}

func TestNackLadderRetry(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	seedRecords(t, store, 1)
	clock := NewFakeClock(time.Now())
	c, err := NewConsumer(ConsumerConfig{
		Store:      store,
		Topic:      testTopic,
		Partitions: 1,
		Policy: RetryPolicy{
			DelayLadder: []time.Duration{time.Second, 10 * time.Second},
			MaxAttempts: 4,
		},
		Clock: clock,
	})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(c.Close)

	d := mustPoll(t, c)
	if d.Attempt != 1 {
		t.Fatalf("first attempt = %d", d.Attempt)
	}
	if err := c.Nack(context.Background(), d, "boom"); err != nil {
		t.Fatal(err)
	}
	if d := mustPoll(t, c); d != nil {
		t.Fatal("delayed retry must not be pollable immediately")
	}

	clock.Advance(time.Second)
	if err := c.RetryDue(context.Background()); err != nil {
		t.Fatal(err)
	}
	d2 := mustPoll(t, c)
	if d2 == nil || d2.Attempt != 2 || d2.Offset != d.Offset {
		t.Fatalf("retry delivery mismatch: %+v", d2)
	}

	if err := c.Nack(context.Background(), d2, "again"); err != nil {
		t.Fatal(err)
	}
	clock.Advance(9 * time.Second)
	_ = c.RetryDue(context.Background())
	if d := mustPoll(t, c); d != nil {
		t.Fatal("second ladder delay not yet elapsed")
	}
	clock.Advance(time.Second)
	_ = c.RetryDue(context.Background())
	d3 := mustPoll(t, c)
	if d3 == nil || d3.Attempt != 3 {
		t.Fatalf("third attempt expected: %+v", d3)
	}
	if off, _ := c.CommittedOffset(0); off != 0 {
		t.Fatalf("retried record holds back watermark, got %d", off)
	}

	if err := c.Ack(context.Background(), d3); err != nil {
		t.Fatal(err)
	}
	if off, _ := c.CommittedOffset(0); off != 1 {
		t.Fatalf("ack after retry advances watermark, got %d", off)
	}
	if c.PendingCount() != 0 {
		t.Fatalf("no pending deliveries remain, got %d", c.PendingCount())
	}
}

func TestNackExhaustionMovesToDLQ(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	seedRecords(t, store, 2)
	c := newTestConsumer(t, store, RetryPolicy{
		DelayLadder: []time.Duration{time.Millisecond, 10 * time.Millisecond},
		MaxAttempts: 2,
	})

	d0 := mustPoll(t, c)
	d1 := mustPoll(t, c)

	if err := c.Nack(context.Background(), d0, "fatal"); err != nil {
		t.Fatal(err)
	}
	clock := c.clock.(*FakeClock)
	clock.Advance(time.Millisecond)
	if err := c.RetryDue(context.Background()); err != nil {
		t.Fatal(err)
	}
	d0Retry := mustPoll(t, c)
	if d0Retry == nil || d0Retry.Attempt != 2 {
		t.Fatalf("second attempt expected: %+v", d0Retry)
	}
	if err := c.Nack(context.Background(), d0Retry, "fatal again"); err != nil {
		t.Fatal(err)
	}

	dlq, err := ReadDLQ(store)
	if err != nil {
		t.Fatal(err)
	}
	if len(dlq) != 1 {
		t.Fatalf("one DLQ message expected, got %d", len(dlq))
	}
	msg := dlq[0]
	if msg.OriginalTopic != testTopic || msg.OriginalPartition != 0 ||
		msg.OriginalOffset != 0 || msg.Attempts != 2 || msg.Reason != "fatal again" {
		t.Fatalf("DLQ metadata lost: %+v", msg)
	}
	if string(msg.Value) != "msg-a" || len(msg.Headers) != 1 {
		t.Fatalf("DLQ payload/headers not preserved: %+v", msg)
	}

	// Offset zero is settled through the DLQ, so acknowledging offset one
	// releases the watermark up to the log end without losing accounting.
	if off, _ := c.CommittedOffset(0); off != 1 {
		t.Fatalf("DLQ transfer should release watermark to 1, got %d", off)
	}
	if err := c.Ack(context.Background(), d1); err != nil {
		t.Fatal(err)
	}
	if off, _ := c.CommittedOffset(0); off != 2 {
		t.Fatalf("watermark should reach 2, got %d", off)
	}
	if c.PendingCount() != 0 {
		t.Fatalf("pending should be empty, got %d", c.PendingCount())
	}

	// Conservation: every input record is either committed or dead-lettered
	// exactly once.
	offsets, _ := store.TopicOffsets(testTopic, 1)
	if offsets[0] != 2 {
		t.Fatalf("source log must keep both records, got %d", offsets[0])
	}
	dlq2, _ := ReadDLQ(store)
	if len(dlq2) != 1 || dlq2[0].OriginalOffset != msg.OriginalOffset {
		t.Fatal("DLQ must contain exactly one dead letter")
	}
}

func TestConsumerRestoresCommittedOffsets(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	seedRecords(t, store, 3)
	c := newTestConsumer(t, store, RetryPolicy{
		DelayLadder: []time.Duration{time.Second},
		MaxAttempts: 2,
	})
	d0 := mustPoll(t, c)
	d1 := mustPoll(t, c)
	if err := c.Ack(context.Background(), d0); err != nil {
		t.Fatal(err)
	}
	if err := c.Ack(context.Background(), d1); err != nil {
		t.Fatal(err)
	}

	c2, err := NewConsumer(ConsumerConfig{
		Store:      store,
		Topic:      testTopic,
		Partitions: 1,
		Policy: RetryPolicy{
			DelayLadder: []time.Duration{time.Second},
			MaxAttempts: 2,
		},
		Clock: NewFakeClock(time.Now()),
	})
	if err != nil {
		t.Fatal(err)
	}
	off, err := c2.CommittedOffset(0)
	if err != nil || off != 2 {
		t.Fatalf("restored offset = %d err=%v", off, err)
	}
	next := mustPoll(t, c2)
	if next == nil || next.Offset != 2 {
		t.Fatalf("restored consumer resumes at offset 2, got %+v", next)
	}
}

func TestConsumerRejectsInvalidConfig(t *testing.T) {
	store := NewMemoryStore()
	_, err := NewConsumer(ConsumerConfig{
		Store:      store,
		Topic:      testTopic,
		Partitions: 1,
		Policy:     RetryPolicy{MaxAttempts: 3},
	})
	if !errors.Is(err, ErrInvalidConfig) {
		t.Fatalf("empty ladder should be rejected, got %v", err)
	}
}

func TestConsumerRebuildsInflightOnRestart(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	seedRecords(t, store, 4)
	policy := RetryPolicy{
		DelayLadder: []time.Duration{time.Second},
		MaxAttempts: 2,
	}
	c := newTestConsumer(t, store, policy)

	d0 := mustPoll(t, c)
	d1 := mustPoll(t, c)
	if err := c.Ack(context.Background(), d0); err != nil {
		t.Fatal(err)
	}
	if err := c.Nack(context.Background(), d1, "retry me"); err != nil {
		t.Fatal(err)
	}

	c2, err := NewConsumer(ConsumerConfig{
		Store:      store,
		Topic:      testTopic,
		Partitions: 1,
		Policy:     policy,
		Clock:      NewFakeClock(time.Now()),
	})
	if err != nil {
		t.Fatal(err)
	}
	off, _ := c2.CommittedOffset(0)
	if off != 1 {
		t.Fatalf("committed watermark should survive, got %d", off)
	}
	var restarted []int64
	for {
		d, err := c2.Poll(context.Background())
		if err != nil {
			t.Fatal(err)
		}
		if d == nil {
			break
		}
		restarted = append(restarted, d.Offset)
	}
	want := map[int64]bool{1: true, 2: true, 3: true}
	if len(restarted) != 3 {
		t.Fatalf("three unsettled offsets should replay, got %v", restarted)
	}
	for _, offset := range restarted {
		if !want[offset] {
			t.Fatalf("unexpected replayed offset %d", offset)
		}
	}

	dlq, err := ReadDLQ(store)
	if err != nil {
		t.Fatal(err)
	}
	if len(dlq) != 0 {
		t.Fatalf("restart must not fabricate DLQ records, got %d", len(dlq))
	}
}

func TestRetryPolicyDefaultsToLadderPlusOne(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	seedRecords(t, store, 1)
	c, err := NewConsumer(ConsumerConfig{
		Store:      store,
		Topic:      testTopic,
		Partitions: 1,
		Policy: RetryPolicy{
			DelayLadder: []time.Duration{time.Millisecond, time.Millisecond},
		},
		Clock: NewFakeClock(time.Now()),
	})
	if err != nil {
		t.Fatal(err)
	}
	if c.cfg.Policy.MaxAttempts != 3 {
		t.Fatalf("default max attempts = %d, want 3", c.cfg.Policy.MaxAttempts)
	}
}
