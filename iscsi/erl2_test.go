package iscsi

import (
	"errors"
	"runtime"
	"testing"
	"time"
)

// TestERL2TaskReassignment covers the happy path: CID=1 fails, its
// in-flight task is suspended, and a TASK REASSIGN arriving on the healthy
// CID=2 atomically moves allegiance with resume checkpoints intact.
func TestERL2TaskReassignment(t *testing.T) {
	s := NewSession(nil, 0, 8)
	for _, cid := range []uint16{1, 2} {
		if _, err := s.AddConnection(cid); err != nil {
			t.Fatal(err)
		}
	}

	// Task mid-transfer on CID=1: 5 R2Ts issued, 3 data bursts exchanged.
	if err := s.RegisterTask(&Task{ITT: 0xAA, CID: 1, R2TSN: 5, DataSN: 3}); err != nil {
		t.Fatal(err)
	}

	if err := s.FailConnection(1); err != nil {
		t.Fatal(err)
	}
	if got := s.Connection(1).State; got != ConnFailed {
		t.Fatalf("conn1 state = %v, want FAILED", got)
	}
	if got := s.Task(0xAA).State; got != TaskSuspended {
		t.Fatalf("task state = %v, want SUSPENDED", got)
	}

	// TASK REASSIGN with the same ITT arrives on healthy CID=2.
	task, err := s.ReassignTask(0xAA, 2)
	if err != nil {
		t.Fatalf("ReassignTask: %v", err)
	}
	if task.CID != 2 {
		t.Fatalf("allegiance CID = %d, want 2", task.CID)
	}
	if task.State != TaskActive {
		t.Fatalf("task state = %v, want ACTIVE", task.State)
	}
	if task.R2TSN != 5 || task.DataSN != 3 {
		t.Fatalf("resume checkpoints lost: R2TSN=%d DataSN=%d, want 5/3", task.R2TSN, task.DataSN)
	}
	if task.Reassigned != 1 {
		t.Fatalf("Reassigned = %d, want 1", task.Reassigned)
	}
}

// TestERL2RejectsHijack ensures a TASK REASSIGN can never steal a task
// whose allegiance connection is still healthy.
func TestERL2RejectsHijack(t *testing.T) {
	s := NewSession(nil, 0, 8)
	for _, cid := range []uint16{1, 2} {
		if _, err := s.AddConnection(cid); err != nil {
			t.Fatal(err)
		}
	}
	if err := s.RegisterTask(&Task{ITT: 0xBB, CID: 1}); err != nil {
		t.Fatal(err)
	}

	// Both connections healthy: reassignment is a hijack attempt.
	if _, err := s.ReassignTask(0xBB, 2); !errors.Is(err, ErrAllegianceViolation) {
		t.Fatalf("hijack on healthy conn: got %v", err)
	}
	if task := s.Task(0xBB); task.CID != 1 || task.State != TaskActive {
		t.Fatalf("task mutated by rejected hijack: %+v", task)
	}

	// Unknown ITT and dead destination are rejected too.
	if _, err := s.ReassignTask(0xDEAD, 2); !errors.Is(err, ErrUnknownTask) {
		t.Fatalf("unknown ITT: got %v", err)
	}
	if err := s.FailConnection(1); err != nil {
		t.Fatal(err)
	}
	if err := s.FailConnection(2); err != nil {
		t.Fatal(err)
	}
	if _, err := s.ReassignTask(0xBB, 2); !errors.Is(err, ErrConnectionNotActive) {
		t.Fatalf("reassign to failed conn: got %v", err)
	}
}

// TestERL2TimeoutAbort verifies suspended tasks that are not reassigned
// within the recovery timeout are aborted and cleaned up, and the failed
// connection transitions to DROPPED.
func TestERL2TimeoutAbort(t *testing.T) {
	now := time.Unix(1_700_000_000, 0)
	clock := func() time.Time { return now }
	s := NewSession(nil, 0, 8, WithClock(clock), WithTaskTimeout(2*time.Second))

	for _, cid := range []uint16{1, 2} {
		if _, err := s.AddConnection(cid); err != nil {
			t.Fatal(err)
		}
	}
	if err := s.RegisterTask(&Task{ITT: 0xCC, CID: 1}); err != nil {
		t.Fatal(err)
	}
	if err := s.FailConnection(1); err != nil {
		t.Fatal(err)
	}

	// Before the timeout: nothing reaped, task still recoverable.
	now = now.Add(time.Second)
	if aborted := s.ReapExpired(); len(aborted) != 0 {
		t.Fatalf("reaped before timeout: %+v", aborted)
	}
	if s.Task(0xCC) == nil {
		t.Fatal("task vanished before timeout")
	}

	// Timeout expires without reassignment: abort and clean up.
	now = now.Add(2 * time.Second)
	aborted := s.ReapExpired()
	if len(aborted) != 1 || aborted[0].ITT != 0xCC || aborted[0].State != TaskAborted {
		t.Fatalf("aborted = %+v, want task 0xCC ABORTED", aborted)
	}
	if s.Task(0xCC) != nil {
		t.Fatal("aborted task still tracked")
	}
	if got := s.Connection(1).State; got != ConnDropped {
		t.Fatalf("conn1 state = %v, want DROPPED", got)
	}

	// Late TASK REASSIGN for the aborted task must fail.
	if _, err := s.ReassignTask(0xCC, 2); !errors.Is(err, ErrUnknownTask) {
		t.Fatalf("late reassign: got %v", err)
	}
}

// TestERL2ConcurrentRace exercises reassignment racing with submissions and
// connection failure under -race.
func TestERL2ConcurrentRace(t *testing.T) {
	s := NewSession(nil, 0, 16)
	for cid := uint16(1); cid <= 3; cid++ {
		if _, err := s.AddConnection(cid); err != nil {
			t.Fatal(err)
		}
	}

	done := make(chan struct{})
	go func() {
		for i := uint32(0); ; i++ {
			select {
			case <-done:
				return
			default:
			}
			_ = s.Submit(&Command{CmdSN: i % 8, ITT: i, CID: 2, Immediate: true})
			_, _ = s.SendResponse(2, i, nil)
			_ = s.AckResponses(2, i)
			runtime.Gosched()
		}
	}()

	for round := 0; round < 200; round++ {
		itt := uint32(0x1000 + round)
		if err := s.RegisterTask(&Task{ITT: itt, CID: 1, R2TSN: uint32(round)}); err != nil {
			t.Fatal(err)
		}
		if err := s.FailConnection(1); err != nil {
			t.Fatal(err)
		}
		if _, err := s.ReassignTask(itt, 3); err != nil {
			t.Fatalf("round %d: %v", round, err)
		}
		s.CompleteTask(itt)
		// Revive CID=1 for the next round by re-failing CID=3 semantics:
		// simply re-add allegiance by resetting the connection state.
		c := s.Connection(1)
		s.mu.Lock()
		c.State = ConnActive
		s.mu.Unlock()
	}
	close(done)
}
