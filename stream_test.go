package jetstream

import (
	"errors"
	"testing"
	"time"
)

func testClock() *FakeClock {
	return NewFakeClock(time.Date(2026, 11, 30, 8, 0, 0, 0, time.UTC))
}

func newTestStream(t *testing.T, cfg StreamConfig) (*Stream, *FakeClock) {
	t.Helper()
	clock := testClock()
	if cfg.Name == "" {
		cfg.Name = "TEST"
	}
	stream, err := NewStreamWithClock(cfg, clock)
	if err != nil {
		t.Fatalf("NewStreamWithClock: %v", err)
	}
	return stream, clock
}

func mustAdd(t *testing.T, stream *Stream, subject string, data ...byte) *StoredMessage {
	t.Helper()
	msg, err := stream.Add(subject, data)
	if err != nil {
		t.Fatalf("Add(%q): %v", subject, err)
	}
	return msg
}

func TestStreamWildcardAndSequenceRetention(t *testing.T) {
	t.Parallel()
	stream, _ := newTestStream(t, StreamConfig{
		Subjects: []string{"orders.*", "audit.>"},
		MaxMsgs:  3,
	})

	mustAdd(t, stream, "orders.created", '1')
	audit := mustAdd(t, stream, "audit.user.login", '2')
	mustAdd(t, stream, "orders.updated", '3')
	mustAdd(t, stream, "audit.admin.delete", '4')

	if _, err := stream.Add("metrics.cpu", []byte("x")); !errors.Is(err, ErrInvalidSubject) {
		t.Fatalf("Add outside stream subjects error = %v, want ErrInvalidSubject", err)
	}
	state := stream.State()
	if state.Messages != 3 || state.FirstSeq != 2 || state.LastSeq != 4 || state.NextSeq != 5 {
		t.Fatalf("unexpected state after MaxMsgs: %+v", state)
	}
	if _, err := stream.Get(1); !errors.Is(err, ErrNotFound) {
		t.Fatalf("evicted message still present: %v", err)
	}
	if audit.Sequence != 2 {
		t.Fatalf("audit sequence = %d, want 2", audit.Sequence)
	}

	if !stream.Delete(3) {
		t.Fatal("Delete(3) = false")
	}
	if _, err := stream.Get(3); !errors.Is(err, ErrNotFound) {
		t.Fatalf("deleted message still present: %v", err)
	}
	if stream.NextSequence() != 5 {
		t.Fatalf("NextSequence after delete = %d, want 5", stream.NextSequence())
	}
	mustAdd(t, stream, "orders.created", '5')
	if stream.LastSequence() != 5 {
		t.Fatalf("sequence was reused after delete: last=%d", stream.LastSequence())
	}

	if removed := stream.TruncateBefore(5); removed != 2 {
		t.Fatalf("TruncateBefore(5) removed %d, want 2", removed)
	}
	if stream.FirstSequence() != 5 {
		t.Fatalf("FirstSequence after truncate = %d, want 5", stream.FirstSequence())
	}
	if removed := stream.Purge(); removed != 1 {
		t.Fatalf("Purge removed %d, want 1", removed)
	}
	if stream.NextSequence() != 6 {
		t.Fatalf("Purge reset NextSequence to %d, want 6", stream.NextSequence())
	}
}

func TestStreamMaxAgeAndDiscardNew(t *testing.T) {
	t.Parallel()
	stream, clock := newTestStream(t, StreamConfig{MaxAge: 10 * time.Second})
	mustAdd(t, stream, "events.one", '1')
	clock.Advance(9 * time.Second)
	if stream.State().Messages != 1 {
		t.Fatal("message expired too early")
	}
	clock.Advance(time.Second)
	if stream.State().Messages != 0 {
		t.Fatal("message did not expire at MaxAge")
	}

	stream, _ = newTestStream(t, StreamConfig{MaxMsgs: 1, Discard: DiscardNew})
	mustAdd(t, stream, "events.one", '1')
	if _, err := stream.Add("events.two", []byte("2")); !errors.Is(err, ErrDiscardNew) {
		t.Fatalf("second Add error = %v, want ErrDiscardNew", err)
	}
}

func TestRetentionPolicies(t *testing.T) {
	t.Parallel()
	stream, _ := newTestStream(t, StreamConfig{Retention: WorkQueuePolicy})
	mustAdd(t, stream, "jobs.one", '1')
	consumer, err := NewConsumer(stream, ConsumerConfig{Name: "worker"})
	if err != nil {
		t.Fatal(err)
	}
	msg := pullOne(t, consumer)
	if err := msg.Ack(); err != nil {
		t.Fatal(err)
	}
	if _, err := stream.Get(msg.StreamSequence); !errors.Is(err, ErrNotFound) {
		t.Fatalf("WorkQueue message not removed after ack: %v", err)
	}

	interest, _ := newTestStream(t, StreamConfig{Retention: InterestPolicy})
	mustAdd(t, interest, "events.one", '1')
	first, err := NewConsumer(interest, ConsumerConfig{Name: "first"})
	if err != nil {
		t.Fatal(err)
	}
	second, err := NewConsumer(interest, ConsumerConfig{Name: "second"})
	if err != nil {
		t.Fatal(err)
	}
	firstMsg := pullOne(t, first)
	secondMsg := pullOne(t, second)
	if err := firstMsg.Ack(); err != nil {
		t.Fatal(err)
	}
	if _, err := interest.Get(firstMsg.StreamSequence); err != nil {
		t.Fatalf("Interest retention removed message before all consumers acked: %v", err)
	}
	if err := secondMsg.Ack(); err != nil {
		t.Fatal(err)
	}
	if _, err := interest.Get(firstMsg.StreamSequence); !errors.Is(err, ErrNotFound) {
		t.Fatalf("Interest retention did not remove fully acknowledged message: %v", err)
	}
}
