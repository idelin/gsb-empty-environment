package siptrans

import "testing"

// Non-INVITE server: Trying absorbs retransmissions, Completed
// re-sends the final response, Timer J (64*T1) terminates.
func TestNonInviteServerLifecycle(t *testing.T) {
	clock, tr, tu, l := newTestLayer()
	req := registerReq("n1")
	if err := l.Receive(req); err != nil {
		t.Fatal(err)
	}
	if len(tu.requests) != 1 || tu.requests[0].tx == nil {
		t.Fatal("request not passed to TU")
	}
	srv := tu.requests[0].tx.(*NonInviteServerTx)
	if srv.State() != StateTrying {
		t.Fatalf("want Trying, got %s", srv.State())
	}
	// Retransmissions are absorbed while Trying.
	if err := l.Receive(req); err != nil {
		t.Fatal(err)
	}
	if len(tu.requests) != 1 || tr.count() != 0 {
		t.Fatal("retransmission in Trying must be absorbed silently")
	}
	// Provisional response: retransmissions now re-send it.
	if err := srv.Respond(NewResponse(req, 100, "Trying")); err != nil {
		t.Fatal(err)
	}
	if srv.State() != StateProceeding {
		t.Fatalf("want Proceeding, got %s", srv.State())
	}
	if err := l.Receive(req); err != nil {
		t.Fatal(err)
	}
	if tr.countResponses(100) != 2 {
		t.Fatalf("want 100 re-sent, got %d", tr.countResponses(100))
	}
	// Final response: Completed, retransmissions re-send it.
	if err := srv.Respond(NewResponse(req, 200, "OK")); err != nil {
		t.Fatal(err)
	}
	if srv.State() != StateCompleted {
		t.Fatalf("want Completed, got %s", srv.State())
	}
	if err := l.Receive(req); err != nil {
		t.Fatal(err)
	}
	if tr.countResponses(200) != 2 {
		t.Fatalf("want 200 re-sent, got %d", tr.countResponses(200))
	}
	// Timer J = 64*T1 terminates the transaction silently.
	clock.Advance(64 * t1)
	if srv.State() != StateTerminated {
		t.Fatalf("want Terminated after Timer J, got %s", srv.State())
	}
	if len(tu.timeouts) != 0 || l.ServerTransactions() != 0 {
		t.Fatal("Timer J expiry must be silent and remove the transaction")
	}
	// A request arriving after termination starts a fresh transaction.
	if err := l.Receive(req); err != nil {
		t.Fatal(err)
	}
	if len(tu.requests) != 2 {
		t.Fatal("request after Timer J must create a new transaction")
	}
}

// On a reliable transport Timer J is zero: Completed terminates
// immediately after the final response.
func TestNonInviteServerReliableTransport(t *testing.T) {
	_, _, tu, l := newTestLayer()
	req := registerReq("n2")
	req.Via.Transport = "TLS"
	if err := l.Receive(req); err != nil {
		t.Fatal(err)
	}
	srv := tu.requests[0].tx.(*NonInviteServerTx)
	if err := srv.Respond(NewResponse(req, 200, "OK")); err != nil {
		t.Fatal(err)
	}
	if srv.State() != StateTerminated {
		t.Fatalf("want immediate Terminated (Timer J=0), got %s", srv.State())
	}
	if l.ServerTransactions() != 0 {
		t.Fatal("transaction not removed on reliable transport")
	}
}

// The TU may not send a second final response.
func TestNonInviteServerRespondStateGuards(t *testing.T) {
	_, _, tu, l := newTestLayer()
	req := registerReq("n3")
	if err := l.Receive(req); err != nil {
		t.Fatal(err)
	}
	srv := tu.requests[0].tx.(*NonInviteServerTx)
	if err := srv.Respond(NewResponse(req, 200, "OK")); err != nil {
		t.Fatal(err)
	}
	if err := srv.Respond(NewResponse(req, 404, "Not Found")); err == nil {
		t.Fatal("second final response accepted in Completed state")
	}
}

// CANCEL gets its own non-INVITE server transaction even though it
// shares the INVITE's branch: the CSeq method separates the keys.
func TestCancelFormsSeparateTransaction(t *testing.T) {
	_, _, tu, l := newTestLayer()
	inv := inviteReq("n4")
	if err := l.Receive(inv); err != nil {
		t.Fatal(err)
	}
	cancel := NewRequest(MethodCancel, inv.Via.SentBy, "UDP", "n4", 1)
	if err := l.Receive(cancel); err != nil {
		t.Fatal(err)
	}
	if l.ServerTransactions() != 2 {
		t.Fatalf("want INVITE + CANCEL transactions, got %d", l.ServerTransactions())
	}
	if len(tu.requests) != 2 || tu.requests[1].req.Method != MethodCancel {
		t.Fatal("CANCEL not delivered as its own transaction")
	}
}
