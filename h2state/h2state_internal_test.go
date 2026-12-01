package h2state

import "testing"

func TestWindowNegativeRecovery(t *testing.T) {
	w := window{available: 100}
	if got := w.takeSend(150); got != 100 {
		t.Fatalf("takeSend = %d, want 100", got)
	}
	// RFC 9113 6.9.2: a smaller INITIAL_WINDOW_SIZE drives the window negative.
	if err := w.adjustInitial(-200); err != nil {
		t.Fatalf("adjustInitial: %v", err)
	}
	if w.available != -200 {
		t.Fatalf("negative window = %d, want -200", w.available)
	}
	if got := w.takeSend(10); got != 0 {
		t.Fatalf("takeSend on negative window = %d, want 0", got)
	}
	// Partial healing must still block sending.
	if err := w.grantSend(150); err != nil {
		t.Fatalf("grantSend partial: %v", err)
	}
	if w.available != -50 {
		t.Fatalf("partly healed window = %d, want -50", w.available)
	}
	if err := w.grantSend(50); err != nil {
		t.Fatalf("grantSend heal: %v", err)
	}
	if w.available != 0 {
		t.Fatalf("healed window = %d, want 0", w.available)
	}
	if err := w.grantSend(35); err != nil {
		t.Fatalf("grantSend top-up: %v", err)
	}
	if got := w.takeSend(40); got != 35 {
		t.Fatalf("takeSend after recovery = %d, want 35", got)
	}
}

func TestWindowOverflow(t *testing.T) {
	w := window{available: MaxWindowSize}
	err := w.grantSend(1)
	if err == nil {
		t.Fatal("grantSend past 2^31-1 must fail")
	}
	ce, ok := err.(*ConnectionError)
	if !ok || ce.Code != ErrCodeFlowControl {
		t.Fatalf("error = %v, want FLOW_CONTROL_ERROR connection error", err)
	}

	// A settings delta that would cross the ceiling is rejected as well.
	w2 := window{available: MaxWindowSize - 10}
	if err := w2.adjustInitial(11); err == nil {
		t.Fatal("adjustInitial overflow must fail")
	}

	// Zero-length WINDOW_UPDATE increments are protocol errors.
	if err := w.grantSend(0); err == nil {
		t.Fatal("zero increment must fail")
	}
}

func TestWindowReceiveFlowControl(t *testing.T) {
	w := window{available: 10}
	if err := w.accountReceive(6); err != nil {
		t.Fatalf("accountReceive: %v", err)
	}
	if err := w.accountReceive(5); err == nil {
		t.Fatal("over-drawing the receive window must fail")
	}
	credit := w.releaseReceive()
	if credit != 6 || w.available != 10 || w.consumed != 0 {
		t.Fatalf("releaseReceive credit=%d available=%d consumed=%d", credit, w.available, w.consumed)
	}
}

func TestSchedulerUrgencyPreemption(t *testing.T) {
	s := NewScheduler()
	mustAdd(t, s, 1, Priority{Urgency: 5}, true)
	mustAdd(t, s, 2, Priority{Urgency: 2}, true)
	mustAdd(t, s, 3, Priority{Urgency: 0}, true)

	// The most urgent ready node is always selected; non-incremental nodes
	// keep the FIFO head even after Sent is acknowledged.
	for i := 0; i < 3; i++ {
		got, ok := s.Next()
		if !ok || got != 3 {
			t.Fatalf("Next = %d (ok=%v), want urgent stream 3", got, ok)
		}
		s.Sent(got)
	}

	// Removing urgent nodes hands the slot to the next urgency level in order.
	s.Remove(3)
	got, ok := s.Next()
	if !ok || got != 2 {
		t.Fatalf("Next after remove = %d, want 2", got)
	}
	s.Remove(2)
	got, ok = s.Next()
	if !ok || got != 1 {
		t.Fatalf("Next after remove = %d, want 1", got)
	}
}

func TestSchedulerNonIncrementalBeforeIncremental(t *testing.T) {
	s := NewScheduler()
	mustAdd(t, s, 1, Priority{Urgency: 0, Incremental: true}, true)
	mustAdd(t, s, 2, Priority{Urgency: 0}, true)

	// With a single non-incremental node it stays ahead of the incremental
	// node even after multiple emissions.
	for i := 0; i < 3; i++ {
		got, _ := s.Next()
		if got != 2 {
			t.Fatalf("non-incremental stream must run first, got %d", got)
		}
		s.Sent(2)
	}
	// Once every non-incremental node is gone, the incremental node runs.
	s.Remove(2)
	got, _ := s.Next()
	if got != 1 {
		t.Fatalf("incremental stream should run last, got %d", got)
	}
}

func TestSchedulerIncrementalRoundRobin(t *testing.T) {
	s := NewScheduler()
	mustAdd(t, s, 1, Priority{Incremental: true}, true)
	mustAdd(t, s, 2, Priority{Incremental: true}, true)
	mustAdd(t, s, 3, Priority{Incremental: true}, true)

	var order []uint32
	for i := 0; i < 6; i++ {
		id, ok := s.Next()
		if !ok {
			t.Fatal("scheduler unexpectedly empty")
		}
		order = append(order, id)
		s.Sent(id)
	}
	want := []uint32{1, 2, 3, 1, 2, 3}
	for i := range want {
		if order[i] != want[i] {
			t.Fatalf("order = %v, want %v", order, want)
		}
	}
}

func TestSchedulerChooseSkipsBlocked(t *testing.T) {
	s := NewScheduler()
	mustAdd(t, s, 1, Priority{Urgency: 0, Incremental: true}, true)
	mustAdd(t, s, 2, Priority{Urgency: 0, Incremental: true}, true)

	blocked := map[uint32]bool{1: true}
	id, ok := s.Choose(func(candidate uint32) bool { return !blocked[candidate] })
	if !ok || id != 2 {
		t.Fatalf("Choose = %d ok=%v, want 2", id, ok)
	}
	// A skipped stream must not advance the round-robin cursor.
	id, _ = s.Next()
	if id != 1 {
		t.Fatalf("cursor advanced despite skip, Next = %d want 1", id)
	}
}

func TestSchedulerRemoveKeepsCursorConsistent(t *testing.T) {
	s := NewScheduler()
	mustAdd(t, s, 1, Priority{Incremental: true}, true)
	mustAdd(t, s, 2, Priority{Incremental: true}, true)
	mustAdd(t, s, 3, Priority{Incremental: true}, true)
	s.Sent(1) // cursor now at stream 2
	s.Remove(2)
	id, ok := s.Next()
	if !ok || id != 3 {
		t.Fatalf("Next after remove = %d, want 3", id)
	}
}

func TestParsePriorityField(t *testing.T) {
	p, err := ParsePriorityField("u=3, i")
	if err != nil || p.Urgency != 3 || !p.Incremental {
		t.Fatalf("parse = %+v err=%v", p, err)
	}
	p, err = ParsePriorityField("u=8")
	if err == nil {
		t.Fatalf("out-of-range urgency accepted: %+v", p)
	}
	p, err = ParsePriorityField("u=2, unknown=yes")
	if err != nil || p.Urgency != 2 || p.Incremental {
		t.Fatalf("unknown token handling = %+v err=%v", p, err)
	}
}

func mustAdd(t *testing.T, s *Scheduler, id uint32, p Priority, ready bool) {
	t.Helper()
	if err := s.Add(id, p, ready); err != nil {
		t.Fatalf("Add(%d): %v", id, err)
	}
}
