package siptrans

import "testing"

func TestKeyRequiresMagicCookie(t *testing.T) {
	m := NewRequest(MethodInvite, "host:5060", "UDP", "abc", 1)
	m.Via.Branch = "plain-old-branch"
	if _, err := keyFromMessage(m); err != ErrNoMagicCookie {
		t.Fatalf("want ErrNoMagicCookie, got %v", err)
	}

	m.Via.Branch = MagicCookie + "abc"
	if _, err := keyFromMessage(m); err != nil {
		t.Fatalf("valid branch rejected: %v", err)
	}
}

func TestKeyComposition(t *testing.T) {
	m := NewRequest(MethodBye, "Bob.Example.COM:5060", "TCP", "xyz", 7)
	k, err := keyFromMessage(m)
	if err != nil {
		t.Fatal(err)
	}
	want := Key{Branch: MagicCookie + "xyz", SentBy: "bob.example.com:5060", Method: MethodBye}
	if k != want {
		t.Fatalf("want key %v, got %v", want, k)
	}
}

// The ACK to a non-2xx response carries the INVITE's branch and a CSeq
// whose method is INVITE, so it derives the very same key as the INVITE.
func TestAckDerivesInviteKey(t *testing.T) {
	inv := inviteReq("k1")
	ack := ackTo(inv)
	ki, err1 := keyFromMessage(inv)
	ka, err2 := keyFromMessage(ack)
	if err1 != nil || err2 != nil {
		t.Fatalf("key errors: %v %v", err1, err2)
	}
	if ki != ka {
		t.Fatalf("ACK key %v does not match INVITE key %v", ka, ki)
	}
}

func TestResponseRoutingByBranch(t *testing.T) {
	_, _, tu, l := newTestLayer()

	tx1, err := l.NewInviteClientTx(inviteReq("r1"))
	if err != nil {
		t.Fatal(err)
	}
	tx2, err := l.NewInviteClientTx(inviteReq("r2"))
	if err != nil {
		t.Fatal(err)
	}

	if err := l.Receive(NewResponse(tx2.Request(), 180, "Ringing")); err != nil {
		t.Fatal(err)
	}
	if len(tu.responses) != 1 || tu.responses[0].tx != ClientTx(tx2) {
		t.Fatalf("response routed to wrong transaction: %+v", tu.responses)
	}
	if tx1.State() != StateCalling || tx2.State() != StateProceeding {
		t.Fatalf("states: tx1=%s tx2=%s", tx1.State(), tx2.State())
	}
}

func TestResponseSentByMismatch(t *testing.T) {
	_, _, _, l := newTestLayer()
	if _, err := l.NewInviteClientTx(inviteReq("sb1")); err != nil {
		t.Fatal(err)
	}
	resp := NewResponse(inviteReq("sb1"), 180, "Ringing")
	resp.Via.SentBy = "somebody-else.example.com"
	if err := l.Receive(resp); err != ErrNoTransaction {
		t.Fatalf("want ErrNoTransaction, got %v", err)
	}
}

func TestResponseMethodMismatch(t *testing.T) {
	_, _, _, l := newTestLayer()
	if _, err := l.NewInviteClientTx(inviteReq("mm1")); err != nil {
		t.Fatal(err)
	}
	// Same branch/sent-by but a CSeq method that names no live transaction.
	resp := NewResponse(inviteReq("mm1"), 200, "OK")
	resp.CSeq.Method = MethodBye
	if err := l.Receive(resp); err != ErrNoTransaction {
		t.Fatalf("want ErrNoTransaction, got %v", err)
	}
}

func TestReceiveRejectsNonCookieMessages(t *testing.T) {
	_, _, _, l := newTestLayer()
	m := inviteReq("x")
	m.Via.Branch = "rfc2543-branch"
	if err := l.Receive(m); err != ErrNoMagicCookie {
		t.Fatalf("want ErrNoMagicCookie, got %v", err)
	}
	if l.ServerTransactions() != 0 {
		t.Fatal("no server transaction may be created for non-cookie requests")
	}
}

// An ACK must never match an INVITE server transaction that sent a 2xx:
// that ACK is end-to-end and belongs to the TU alone.
func TestAckTo2xxNeverMatchesTransaction(t *testing.T) {
	clock, _, tu, l := newTestLayer()
	inv := inviteReq("a2")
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

	// End-to-end ACK with a fresh branch: no match, delivered to the TU.
	e2eAck := NewRequest(MethodAck, "alice.example.com:5060", "UDP", "new-branch", 1)
	e2eAck.CSeq.Method = MethodInvite
	if err := l.Receive(e2eAck); err != nil {
		t.Fatal(err)
	}
	if srv.State() != StateAccepted {
		t.Fatalf("end-to-end ACK disturbed transaction: %s", srv.State())
	}
	last := tu.requests[len(tu.requests)-1]
	if last.tx != nil || last.req != e2eAck {
		t.Fatal("end-to-end ACK must reach the TU without a transaction")
	}

	// Even an ACK replaying the INVITE's own branch must not match the
	// Accepted transaction.
	if err := l.Receive(ackTo(inv)); err != nil {
		t.Fatal(err)
	}
	if srv.State() != StateAccepted {
		t.Fatalf("same-branch ACK disturbed Accepted transaction: %s", srv.State())
	}

	clock.Advance(64 * t1)
	if srv.State() != StateTerminated {
		t.Fatalf("want Terminated after Timer L, got %s", srv.State())
	}
}
