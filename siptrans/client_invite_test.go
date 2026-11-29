package siptrans

import (
	"testing"
	"time"
)

// Timer A retransmits the INVITE at T1, 2*T1, 4*T1, ... on UDP.
func TestInviteClientTimerADoubling(t *testing.T) {
	clock, tr, _, l := newTestLayer()
	if _, err := l.NewInviteClientTx(inviteReq("a1")); err != nil {
		t.Fatal(err)
	}
	if tr.countRequests(MethodInvite) != 1 {
		t.Fatal("INVITE not sent on creation")
	}
	// Fire times: 0.5s, 1.5s, 3.5s, 7.5s, 15.5s (intervals double, uncapped).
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
		{8 * t1, 5}, // next at 15.5s
		{8 * t1, 6}, // fires at 15.5s
	}
	for i, c := range checkpoints {
		clock.Advance(c.advance)
		if got := tr.countRequests(MethodInvite); got != c.want {
			t.Fatalf("step %d: want %d INVITEs sent, got %d", i, c.want, got)
		}
	}
}

// A 1xx response moves the transaction to Proceeding and cancels Timer A.
func TestInviteClientProvisionalCancelsTimerA(t *testing.T) {
	clock, tr, tu, l := newTestLayer()
	tx, err := l.NewInviteClientTx(inviteReq("a2"))
	if err != nil {
		t.Fatal(err)
	}
	if err := l.Receive(NewResponse(tx.Request(), 180, "Ringing")); err != nil {
		t.Fatal(err)
	}
	if tx.State() != StateProceeding {
		t.Fatalf("want Proceeding, got %s", tx.State())
	}
	if len(tu.responses) != 1 || tu.responses[0].resp.StatusCode != 180 {
		t.Fatalf("1xx not passed to TU: %+v", tu.responses)
	}
	// No retransmission may occur after the 1xx, for the rest of Timer B.
	clock.Advance(30 * time.Second)
	if got := tr.countRequests(MethodInvite); got != 1 {
		t.Fatalf("Timer A still firing after 1xx: %d INVITEs sent", got)
	}
	if tx.State() != StateProceeding {
		t.Fatalf("want still Proceeding, got %s", tx.State())
	}
}

// Timer B terminates the transaction at 64*T1 with a timeout to the TU.
func TestInviteClientTimerBTimeout(t *testing.T) {
	clock, _, tu, l := newTestLayer()
	tx, err := l.NewInviteClientTx(inviteReq("a3"))
	if err != nil {
		t.Fatal(err)
	}
	clock.Advance(64*t1 - time.Millisecond)
	if tx.State() == StateTerminated {
		t.Fatal("terminated before 64*T1")
	}
	clock.Advance(time.Millisecond)
	if tx.State() != StateTerminated {
		t.Fatalf("want Terminated, got %s", tx.State())
	}
	if len(tu.timeouts) != 1 || tu.timeouts[0] != TimerB {
		t.Fatalf("want Timer B timeout, got %v", tu.timeouts)
	}
	if len(tu.terminated) != 1 || l.ClientTransactions() != 0 {
		t.Fatal("transaction not removed from the layer")
	}
	// A late response finds no transaction.
	if err := l.Receive(NewResponse(tx.Request(), 200, "OK")); err != ErrNoTransaction {
		t.Fatalf("want ErrNoTransaction for late response, got %v", err)
	}
}

// RFC 6026: a 2xx moves the client transaction to Accepted (Timer M),
// where forked/retransmitted 2xx responses keep being passed to the TU.
func TestInviteClientAcceptedAbsorbsForked2xx(t *testing.T) {
	clock, tr, tu, l := newTestLayer()
	tx, err := l.NewInviteClientTx(inviteReq("a4"))
	if err != nil {
		t.Fatal(err)
	}
	if err := l.Receive(NewResponse(tx.Request(), 200, "OK")); err != nil {
		t.Fatal(err)
	}
	if tx.State() != StateAccepted {
		t.Fatalf("want Accepted, got %s", tx.State())
	}
	// Forking proxies deliver further 2xx responses (different branches
	// on the wire map here per downstream branch; retransmissions share
	// the branch). All must be absorbed and forwarded.
	clock.Advance(time.Second)
	for i := 0; i < 3; i++ {
		if err := l.Receive(NewResponse(tx.Request(), 200, "OK")); err != nil {
			t.Fatal(err)
		}
		clock.Advance(time.Second)
	}
	if len(tu.responses) != 4 {
		t.Fatalf("want 4 responses passed to TU, got %d", len(tu.responses))
	}
	if tx.State() != StateAccepted {
		t.Fatalf("want still Accepted, got %s", tx.State())
	}
	// No ACK may be generated for a 2xx, and no INVITE retransmission.
	if tr.countRequests(MethodAck) != 0 || tr.countRequests(MethodInvite) != 1 {
		t.Fatalf("unexpected traffic in Accepted: %+v", tr.sent)
	}
	// A late 1xx in Accepted is absorbed silently.
	if err := l.Receive(NewResponse(tx.Request(), 180, "Ringing")); err != nil {
		t.Fatal(err)
	}
	if len(tu.responses) != 4 {
		t.Fatal("1xx leaked to TU in Accepted")
	}
	// Timer M = 64*T1 terminates the transaction.
	clock.Advance(64 * t1)
	if tx.State() != StateTerminated {
		t.Fatalf("want Terminated after Timer M, got %s", tx.State())
	}
	if len(tu.timeouts) != 0 {
		t.Fatalf("Timer M expiry is silent, got timeouts %v", tu.timeouts)
	}
	if l.ClientTransactions() != 0 {
		t.Fatal("transaction not removed after Timer M")
	}
}

// A 3xx-6xx response moves the transaction to Completed: the transaction
// layer generates the ACK and absorbs response retransmissions.
func TestInviteClientNon2xxCompletedAck(t *testing.T) {
	clock, tr, tu, l := newTestLayer()
	tx, err := l.NewInviteClientTx(inviteReq("a5"))
	if err != nil {
		t.Fatal(err)
	}
	resp := NewResponse(tx.Request(), 486, "Busy Here")
	if err := l.Receive(resp); err != nil {
		t.Fatal(err)
	}
	if tx.State() != StateCompleted {
		t.Fatalf("want Completed, got %s", tx.State())
	}
	ack := tr.last()
	if ack == nil || !ack.IsRequest || ack.Method != MethodAck {
		t.Fatalf("transaction did not emit ACK, last=%+v", ack)
	}
	if ack.Via.Branch != tx.Request().Via.Branch || ack.CSeq.Method != MethodInvite {
		t.Fatalf("ACK does not share INVITE branch/CSeq: %+v", ack)
	}
	if len(tu.responses) != 1 || tu.responses[0].resp.StatusCode != 486 {
		t.Fatal("486 not passed to TU")
	}
	// A retransmitted 486 triggers an ACK retransmission.
	clock.Advance(time.Second)
	if err := l.Receive(resp); err != nil {
		t.Fatal(err)
	}
	if tr.countRequests(MethodAck) != 2 {
		t.Fatalf("want 2 ACKs, got %d", tr.countRequests(MethodAck))
	}
	if len(tu.responses) != 1 {
		t.Fatal("retransmitted final response leaked to TU")
	}
	// Timer D terminates the transaction.
	clock.Advance(DefaultTimerD)
	if tx.State() != StateTerminated {
		t.Fatalf("want Terminated after Timer D, got %s", tx.State())
	}
}

// On a reliable transport Timer A is disabled and Timer D is zero.
func TestInviteClientReliableTransport(t *testing.T) {
	clock, tr, tu, l := newTestLayer()
	req := inviteReq("a6")
	req.Via.Transport = "TLS"
	tx, err := l.NewInviteClientTx(req)
	if err != nil {
		t.Fatal(err)
	}
	// No Timer A: nothing is retransmitted, ever.
	clock.Advance(10 * time.Second)
	if got := tr.countRequests(MethodInvite); got != 1 {
		t.Fatalf("reliable transport retransmitted: %d INVITEs", got)
	}
	// Timer D = 0: Completed collapses into Terminated immediately.
	if err := l.Receive(NewResponse(req, 503, "Service Unavailable")); err != nil {
		t.Fatal(err)
	}
	if tr.countRequests(MethodAck) != 1 {
		t.Fatal("ACK not generated on reliable transport")
	}
	if tx.State() != StateTerminated {
		t.Fatalf("want immediate Terminated (Timer D=0), got %s", tx.State())
	}
	if len(tu.responses) != 1 || len(tu.terminated) != 1 {
		t.Fatalf("TU callbacks wrong: %+v %+v", tu.responses, tu.terminated)
	}
}

// The optional Timer C (proxy use) terminates a Proceeding transaction.
func TestInviteClientTimerC(t *testing.T) {
	clock, _, tu, l := newTestLayer(WithTimerC(3 * time.Minute))
	tx, err := l.NewInviteClientTx(inviteReq("a7"))
	if err != nil {
		t.Fatal(err)
	}
	if err := l.Receive(NewResponse(tx.Request(), 100, "Trying")); err != nil {
		t.Fatal(err)
	}
	clock.Advance(3 * time.Minute)
	if tx.State() != StateTerminated {
		t.Fatalf("want Terminated via Timer C, got %s", tx.State())
	}
	if len(tu.timeouts) != 1 || tu.timeouts[0] != TimerC {
		t.Fatalf("want Timer C timeout, got %v", tu.timeouts)
	}
}
