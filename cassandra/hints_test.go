package cassandra

import (
	"context"
	"errors"
	"testing"
	"time"
)

type recordingWriter struct {
	written []Mutation
	failOn  int
	calls   int
}

func (w *recordingWriter) WriteHint(_ context.Context, _ string, mutation Mutation) error {
	w.calls++
	if w.failOn > 0 && w.calls == w.failOn {
		return ErrNodeDown
	}
	w.written = append(w.written, mutation.Clone())
	return nil
}

func testHint(ts int64) Mutation {
	return Mutation{Key: "k", Cells: map[string]Cell{
		"c": {Timestamp: ts, Value: []byte("v")},
	}}
}

func TestHintStoreWindowAndQuota(t *testing.T) {
	clock := NewFakeClock(time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC))
	manager := NewHintManager(clock, 3*time.Hour, 24*time.Hour, 30)

	manager.MarkDown("n1")
	if err := manager.Store("n1", testHint(1)); err != nil {
		t.Fatalf("initial hint: %v", err)
	}

	clock.Advance(2*time.Hour + 59*time.Minute)
	if err := manager.Store("n1", testHint(2)); err != nil {
		t.Fatalf("hint inside window must be accepted: %v", err)
	}

	clock.Advance(2 * time.Minute)
	err := manager.Store("n1", testHint(3))
	if !errors.Is(err, ErrHintWindowExpired) {
		t.Fatalf("hint past max_hint_window must be refused, got %v", err)
	}
	if manager.Stats("n1").WindowDrop != 1 {
		t.Fatalf("window drop counter = %d, want 1", manager.Stats("n1").WindowDrop)
	}

	// A second down node exercises the byte quota independently.
	manager.MarkDown("n2")
	big := Mutation{Key: "k", Cells: map[string]Cell{
		"c": {Timestamp: 1, Value: make([]byte, 40)},
	}}
	if err := manager.Store("n2", big); !errors.Is(err, ErrHintQuotaExceeded) {
		t.Fatalf("oversized hint must hit quota, got %v", err)
	}
}

func TestHintReplaySkipsGCGraceAndIsIdempotent(t *testing.T) {
	clock := NewFakeClock(time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC))
	gcGrace := 10 * time.Hour
	manager := NewHintManager(clock, 3*time.Hour, gcGrace, 0)
	manager.MarkDown("n1")

	if err := manager.Store("n1", testHint(100)); err != nil {
		t.Fatalf("store hint 1: %v", err)
	}
	clock.Advance(2 * time.Hour)
	if err := manager.Store("n1", testHint(200)); err != nil {
		t.Fatalf("store hint 2: %v", err)
	}

	// Age the first hint beyond gc_grace_seconds while the second stays fresh.
	clock.Advance(9 * time.Hour)
	writer := &recordingWriter{}
	result, err := manager.Replay(context.Background(), "n1", writer)
	if err != nil {
		t.Fatalf("Replay: %v", err)
	}
	if result.SkippedExpired != 1 || result.Replayed != 1 {
		t.Fatalf("replay = %+v, want one skipped and one replayed", result)
	}
	if len(writer.written) != 1 || writer.written[0].Cells["c"].Timestamp != 200 {
		t.Fatalf("only the fresh hint may be delivered: %+v", writer.written)
	}
	if manager.PendingCount("n1") != 0 {
		t.Fatal("expired and replayed hints must leave an empty queue")
	}

	// Replaying again delivers nothing, proving replay consumed the queue.
	again, err := manager.Replay(context.Background(), "n1", writer)
	if err != nil || again.Replayed != 0 {
		t.Fatalf("second replay must be a no-op, got %+v err=%v", again, err)
	}
}

func TestHintReplayRetriesFailedHints(t *testing.T) {
	clock := NewFakeClock(time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC))
	manager := NewHintManager(clock, time.Hour, 24*time.Hour, 0)
	manager.MarkDown("n1")
	for _, ts := range []int64{1, 2, 3} {
		if err := manager.Store("n1", testHint(ts)); err != nil {
			t.Fatalf("store: %v", err)
		}
	}

	failing := &recordingWriter{failOn: 2}
	result, err := manager.Replay(context.Background(), "n1", failing)
	if err != nil {
		t.Fatalf("Replay: %v", err)
	}
	// The second delivery fails: hints after it still drain in FIFO order,
	// and only the failed hint stays queued for the next attempt.
	if result.Failed != 1 || result.Replayed != 2 || manager.PendingCount("n1") != 1 {
		t.Fatalf("failed hint must stay queued: result=%+v pending=%d", result, manager.PendingCount("n1"))
	}

	writer := &recordingWriter{}
	result, err = manager.Replay(context.Background(), "n1", writer)
	if err != nil {
		t.Fatalf("Replay retry: %v", err)
	}
	if result.Replayed != 1 || manager.PendingCount("n1") != 0 {
		t.Fatalf("retry must deliver the single retained hint: %+v", result)
	}
}

func TestHintDownTracking(t *testing.T) {
	clock := NewFakeClock(time.Now())
	manager := NewHintManager(clock, time.Hour, 24*time.Hour, 0)
	if _, down := manager.DownFor("n1"); down {
		t.Fatal("node starts up")
	}
	manager.MarkDown("n1")
	clock.Advance(30 * time.Minute)
	duration, down := manager.DownFor("n1")
	if !down || duration != 30*time.Minute {
		t.Fatalf("down duration = %v down=%v", duration, down)
	}
	// Repeated MarkDown must keep the earliest timestamp.
	clock.Advance(10 * time.Minute)
	manager.MarkDown("n1")
	duration, _ = manager.DownFor("n1")
	if duration != 40*time.Minute {
		t.Fatalf("repeated MarkDown must not reset window, got %v", duration)
	}
	if !manager.MarkUp("n1") {
		t.Fatal("MarkUp must report the node was down")
	}
	if _, down := manager.DownFor("n1"); down {
		t.Fatal("MarkUp clears the down marker")
	}
}
