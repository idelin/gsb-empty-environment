package siptrans

import (
	"testing"
	"time"
)

// A new INVITE server transaction emits 100 Trying and passes the
// request to the TU.
func TestInviteServerAuto100Trying(t *testing.T) {
	_, tr, tu, l := newTestLayer()
	if err := l.Receive(inviteReq("s1")); err != nil {
		t.Fatal(err)
	}
	if tr.countResponses(100) != 1 {
		t.Fatal("100 Trying not sent automatically")
	}
	if len(tu.requests) != 1 || tu.requests[0].tx == nil {
		t.Fatal("INVITE not passed to TU")
	}
	if tu.requests[0].tx.State() != StateProceeding {
		t.Fatalf("want Proceeding, got %s", tu.requests[0].tx.State())
	}
}

// A retransmitted INVITE in Proceeding re-sends the last provisional
// response.
func TestInviteServerRetransmissionResendsLastProvisional(t *testing.T) {
	_, tr, tu, l := newTestLayer()
	inv := inviteReq("s2")
	if err := l.Receive(inv); err != nil {
		t.Fatal(err)
	}
	srv := tu.requests[0].tx.(*InviteServerTx)
	if err := srv.Respond(NewResponse(inv, 180, "Ringing")); err != nil {
		t.Fatal(err)
	}
	if err := l.Receive(inv); err != nil { // retransmission
		t.Fatal(err)
	}
	if tr.countResponses(180) != 2 {
		t.Fatalf("want 180 re-sent, got %d", tr.countResponses(180))
	}
	if len(tu.requests) != 1 {
		t.Fatal("retransmitted INVITE leaked to TU")
	}
}

// RFC 6026: a 2xx from the TU moves the server transaction to Accepted
// (Timer L); retransmitted INVITEs are absorbed because the TU owns 2xx
// retransmissions.
func TestInviteServerAcceptedTimerL(t *testing.T) {
	clock, tr, tu, l := newTestLayer()
	inv := inviteReq("s3")
	if err := l.Receive(inv); err != nil {
		t.Fatal(err)
	}
	srv := tu.requests[0].tx.(*InviteServerTx)
	if err := srv.Respond(NewResponse(inv, 200, "OK")); err != nil {
		t.Fatal(err)
	}
	if srv.State() != StateAccepted {
		t.Fatalf("want Accepted, got %s", srv.State())
	}
	sentBefore := tr.count()
	// Retransmitted INVITEs are absorbed: the transaction must NOT
	// re-send the 2xx (that is the TU's job in Accepted).
	for i := 0; i < 3; i++ {
		if err := l.Receive(inv); err != nil {
			t.Fatal(err)
		}
	}
	if tr.count() != sentBefore {
		t.Fatal("transaction re-sent 2xx in Accepted; TU owns retransmission")
	}
	if len(tu.requests) != 1 {
		t.Fatal("retransmitted INVITE leaked to TU in Accepted")
	}
	// Timer L = 64*T1 terminates the transaction silently.
	clock.Advance(64 * t1)
	if srv.State() != StateTerminated {
		t.Fatalf("want Terminated after Timer L, got %s", srv.State())
	}
	if len(tu.timeouts) != 0 || l.ServerTransactions() != 0 {
		t.Fatal("Timer L expiry must be silent and remove the transaction")
	}
}

// A 3xx-6xx response moves the transaction to Completed: Timer G
// retransmits it (doubling from T1, capped at T2) until the ACK arrives,
// which moves the transaction to Confirmed (Timer I = T4).
func TestInviteServerFailureCompletedConfirmed(t *testing.T) {
	clock, tr, tu, l := newTestLayer()
	inv := inviteReq("s4")
	if err := l.Receive(inv); err != nil {
		t.Fatal(err)
	}
	srv := tu.requests[0].tx.(*InviteServerTx)
	resp := NewResponse(inv, 486, "Busy Here")
	if err := srv.Respond(resp); err != nil {
		t.Fatal(err)
	}
	if srv.State() != StateCompleted {
		t.Fatalf("want Completed, got %s", srv.State())
	}
	// Timer G fire times: 0.5s, 1.5s, 3.5s, 7.5s (T1, 2T1, 4T1 capped T2).
	checkpoints := []struct {
		advance time.Duration
		want    int
	}{
		{t1, 2},     // fires at 0.5s
		{t1, 2},     // next at 1.5s
		{t1, 3},     // fires at 1.5s
		{2 * t1, 3}, // next at 3.5s
		{2 * t1, 4}, // fires at 3.5s
		{8 * t1, 5}, // fires at 7.5s
	}
	for i, c := range checkpoints {
		clock.Advance(c.advance)
		if got := tr.countResponses(486); got != c.want {
			t.Fatalf("step %d: want %d responses sent, got %d", i, c.want, got)
		}
	}
	// A retransmitted INVITE in Completed re-sends the final response.
	if err := l.Receive(inv); err != nil {
		t.Fatal(err)
	}
	if tr.countResponses(486) != 6 {
		t.Fatal("INVITE retransmission in Completed did not re-send 486")
	}
	// The ACK moves the transaction to Confirmed and stops Timer G.
	if err := l.Receive(ackTo(inv)); err != nil {
		t.Fatal(err)
	}
	if srv.State() != StateConfirmed {
		t.Fatalf("want Confirmed, got %s", srv.State())
	}
	sentBefore := tr.count()
	clock.Advance(t4 - time.Millisecond)
	if tr.count() != sentBefore {
		t.Fatal("Timer G kept firing after ACK")
	}
	// Timer I = T4 terminates the transaction silently.
	clock.Advance(time.Millisecond)
	if srv.State() != StateTerminated {
		t.Fatalf("want Terminated after Timer I, got %s", srv.State())
	}
	if len(tu.timeouts) != 0 || l.ServerTransactions() != 0 {
		t.Fatal("Timer I expiry must be silent and remove the transaction")
	}
}

// Without an ACK, Timer H (64*T1) terminates the transaction with a
// timeout notification.
func TestInviteServerTimerHTimeout(t *testing.T) {
	clock, _, tu, l := newTestLayer()
	inv := inviteReq("s5")
	if err := l.Receive(inv); err != nil {
		t.Fatal(err)
	}
	srv := tu.requests[0].tx.(*InviteServerTx)
	if err := srv.Respond(NewResponse(inv, 480, "Temporarily Unavailable")); err != nil {
		t.Fatal(err)
	}
	clock.Advance(64*t1 - time.Millisecond)
	if srv.State() != StateCompleted {
		t.Fatalf("want still Completed, got %s", srv.State())
	}
	clock.Advance(time.Millisecond)
	if srv.State() != StateTerminated {
		t.Fatalf("want Terminated via Timer H, got %s", srv.State())
	}
	if len(tu.timeouts) != 1 || tu.timeouts[0] != TimerH {
		t.Fatalf("want Timer H timeout, got %v", tu.timeouts)
	}
}

// On a reliable transport Timer G is disabled and Timer I is zero.
func TestInviteServerReliableTransport(t *testing.T) {
	clock, tr, tu, l := newTestLayer()
	inv := inviteReq("s6")
	inv.Via.Transport = "TCP"
	if err := l.Receive(inv); err != nil {
		t.Fatal(err)
	}
	srv := tu.requests[0].tx.(*InviteServerTx)
	if err := srv.Respond(NewResponse(inv, 404, "Not Found")); err != nil {
		t.Fatal(err)
	}
	// No Timer G: the 404 is never retransmitted.
	clock.Advance(30 * time.Second)
	if got := tr.countResponses(404); got != 1 {
		t.Fatalf("reliable transport retransmitted: %d responses", got)
	}
	// Timer I = 0: Confirmed collapses into Terminated immediately.
	if err := l.Receive(ackTo(inv)); err != nil {
		t.Fatal(err)
	}
	if srv.State() != StateTerminated {
		t.Fatalf("want immediate Terminated (Timer I=0), got %s", srv.State())
	}
	if len(tu.timeouts) != 0 {
		t.Fatal("no timeout expected when the ACK arrives")
	}
}

// The TU may not respond twice, nor respond after a final response.
func TestInviteServerRespondStateGuards(t *testing.T) {
	_, _, tu, l := newTestLayer()
	inv := inviteReq("s7")
	if err := l.Receive(inv); err != nil {
		t.Fatal(err)
	}
	srv := tu.requests[0].tx.(*InviteServerTx)
	if err := srv.Respond(NewResponse(inv, 200, "OK")); err != nil {
		t.Fatal(err)
	}
	if err := srv.Respond(NewResponse(inv, 486, "Busy")); err == nil {
		t.Fatal("second response accepted in Accepted state")
	}
}
