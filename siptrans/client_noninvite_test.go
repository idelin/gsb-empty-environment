package siptrans

import (
	"testing"
	"time"
)

func registerReq(branch string) *Message {
	return NewRequest(MethodRegister, "registrar.example.com:5060", "UDP", branch, 1)
}

// Timer E doubles from T1 and is capped at T2 while Trying.
func TestNonInviteClientTimerECappedAtT2(t *testing.T) {
	clock, tr, _, l := newTestLayer()
	if _, err := l.NewNonInviteClientTx(registerReq("e1")); err != nil {
		t.Fatal(err)
	}
	// Intervals: T1, 2*T1, 4*T1, then capped at T2.
	// Fire times: 0.5s, 1.5s, 3.5s, 7.5s, 11.5s, 15.5s.
	checkpoints := []struct {
		advance time.Duration
		want    int
	}{
		{t1, 2},
		{t1, 2},     // next fire at 1.5s
		{t1, 3},     // fires at 1.5s
		{2 * t1, 3}, // next fire at 3.5s
		{2 * t1, 4}, // fires at 3.5s
		{8 * t1, 5}, // fires at 7.5s (interval capped at T2)
		{8 * t1, 6}, // fires at 11.5s (still T2, not 8*T1)
		{8 * t1, 7}, // fires at 15.5s
		{4 * t1, 7}, // next fire at 19.5s
	}
	for i, c := range checkpoints {
		clock.Advance(c.advance)
		if got := tr.countRequests(MethodRegister); got != c.want {
			t.Fatalf("step %d: want %d requests sent, got %d", i, c.want, got)
		}
	}
}

// A 1xx moves the transaction to Proceeding and resets Timer E to T2.
func TestNonInviteClientProceedingResetsTimerE(t *testing.T) {
	clock, tr, tu, l := newTestLayer()
	tx, err := l.NewNonInviteClientTx(registerReq("e2"))
	if err != nil {
		t.Fatal(err)
	}
	clock.Advance(t1) // first retransmission at T1
	if tr.countRequests(MethodRegister) != 2 {
		t.Fatal("expected retransmission at T1")
	}
	if err := l.Receive(NewResponse(tx.Request(), 100, "Trying")); err != nil {
		t.Fatal(err)
	}
	if tx.State() != StateProceeding {
		t.Fatalf("want Proceeding, got %s", tx.State())
	}
	if len(tu.responses) != 1 {
		t.Fatal("1xx not passed to TU")
	}
	// Next retransmission exactly T2 later, not the old 2*T1 schedule.
	clock.Advance(t2 - time.Millisecond)
	if got := tr.countRequests(MethodRegister); got != 2 {
		t.Fatalf("Timer E fired early in Proceeding: %d sent", got)
	}
	clock.Advance(time.Millisecond)
	if got := tr.countRequests(MethodRegister); got != 3 {
		t.Fatalf("Timer E did not fire at T2 in Proceeding: %d sent", got)
	}
}

// Timer F terminates the transaction at 64*T1 with a timeout.
func TestNonInviteClientTimerFTimeout(t *testing.T) {
	clock, _, tu, l := newTestLayer()
	tx, err := l.NewNonInviteClientTx(registerReq("e3"))
	if err != nil {
		t.Fatal(err)
	}
	clock.Advance(64 * t1)
	if tx.State() != StateTerminated {
		t.Fatalf("want Terminated, got %s", tx.State())
	}
	if len(tu.timeouts) != 1 || tu.timeouts[0] != TimerF {
		t.Fatalf("want Timer F timeout, got %v", tu.timeouts)
	}
	if l.ClientTransactions() != 0 {
		t.Fatal("transaction not removed after Timer F")
	}
}

// A final response completes the transaction; Timer K (T4) absorbs
// retransmissions before termination.
func TestNonInviteClientCompletedTimerK(t *testing.T) {
	clock, _, tu, l := newTestLayer()
	tx, err := l.NewNonInviteClientTx(registerReq("e4"))
	if err != nil {
		t.Fatal(err)
	}
	resp := NewResponse(tx.Request(), 200, "OK")
	if err := l.Receive(resp); err != nil {
		t.Fatal(err)
	}
	if tx.State() != StateCompleted {
		t.Fatalf("want Completed, got %s", tx.State())
	}
	// Retransmitted final responses are absorbed in Completed.
	if err := l.Receive(resp); err != nil {
		t.Fatal(err)
	}
	if len(tu.responses) != 1 {
		t.Fatalf("final response retransmission leaked to TU: %d", len(tu.responses))
	}
	clock.Advance(t4 - time.Millisecond)
	if tx.State() != StateCompleted {
		t.Fatalf("terminated before Timer K: %s", tx.State())
	}
	clock.Advance(time.Millisecond)
	if tx.State() != StateTerminated {
		t.Fatalf("want Terminated after T4, got %s", tx.State())
	}
	if len(tu.timeouts) != 0 {
		t.Fatalf("Timer K expiry is silent, got %v", tu.timeouts)
	}
}

// On a reliable transport Timer E is disabled and Timer K is zero.
func TestNonInviteClientReliableTransport(t *testing.T) {
	clock, tr, tu, l := newTestLayer()
	req := registerReq("e5")
	req.Via.Transport = "TCP"
	tx, err := l.NewNonInviteClientTx(req)
	if err != nil {
		t.Fatal(err)
	}
	clock.Advance(10 * time.Second)
	if got := tr.countRequests(MethodRegister); got != 1 {
		t.Fatalf("reliable transport retransmitted: %d requests", got)
	}
	if err := l.Receive(NewResponse(req, 200, "OK")); err != nil {
		t.Fatal(err)
	}
	if tx.State() != StateTerminated {
		t.Fatalf("want immediate Terminated (Timer K=0), got %s", tx.State())
	}
	if len(tu.responses) != 1 || len(tu.terminated) != 1 {
		t.Fatal("TU callbacks missing")
	}
}

// INVITE and ACK are rejected by the non-INVITE client transaction.
func TestNonInviteClientRejectsInvite(t *testing.T) {
	_, _, _, l := newTestLayer()
	if _, err := l.NewNonInviteClientTx(inviteReq("e6")); err != ErrInvalidMethod {
		t.Fatalf("want ErrInvalidMethod, got %v", err)
	}
	ack := ackTo(inviteReq("e6"))
	if _, err := l.NewNonInviteClientTx(ack); err != ErrInvalidMethod {
		t.Fatalf("want ErrInvalidMethod for ACK, got %v", err)
	}
}
