package stomp

import (
	"errors"
	"testing"
)

func TestTransactionalSendCommitAndAbort(t *testing.T) {
	var sent []string
	s := connect12(t)
	s.OnSend = func(destination string, _ *Frame) error {
		sent = append(sent, destination)
		return nil
	}

	// Begin + buffered SEND: nothing settles yet, no receipt is emitted.
	mustHandle(t, s, &Frame{
		Command: CmdBegin,
		Header:  NewHeader(HeaderTransaction, "tx1"),
	})
	out := mustHandle(t, s, &Frame{
		Command: CmdSend,
		Header: NewHeader(
			HeaderDestination, "/queue/order",
			HeaderTransaction, "tx1",
			HeaderReceipt, "r-send",
		),
		Body: []byte("create-order"),
	})
	if out != nil {
		t.Fatalf("transactional SEND must not answer before COMMIT: %+v", out)
	}
	if len(sent) != 0 {
		t.Fatalf("buffered SEND fired early: %v", sent)
	}
	if len(s.ActiveTransactions()) != 1 {
		t.Fatal("transaction should stay open")
	}

	// Commit settles the SEND and then emits the deferred receipt.
	out = mustHandle(t, s, &Frame{
		Command: CmdCommit,
		Header: NewHeader(
			HeaderTransaction, "tx1",
			HeaderReceipt, "r-commit",
		),
	})
	if len(sent) != 1 || sent[0] != "/queue/order" {
		t.Fatalf("SEND did not settle on commit: %v", sent)
	}
	if len(out) != 2 {
		t.Fatalf("expected two receipts (action + commit), got %d", len(out))
	}
	if out[0].Command != CmdReceipt || out[1].Command != CmdReceipt {
		t.Fatalf("expected RECEIPT frames: %+v", out)
	}
	r0, _ := out[0].Header.Get(HeaderReceiptID)
	r1, _ := out[1].Header.Get(HeaderReceiptID)
	if r0 != "r-send" || r1 != "r-commit" {
		t.Fatalf("receipt ordering wrong: %v %v", r0, r1)
	}
	if len(s.ActiveTransactions()) != 0 {
		t.Fatal("committed transaction must be removed")
	}

	// A second transaction that is aborted never fires its SEND and its
	// receipt is discarded.
	mustHandle(t, s, &Frame{
		Command: CmdBegin,
		Header:  NewHeader(HeaderTransaction, "tx2"),
	})
	mustHandle(t, s, &Frame{
		Command: CmdSend,
		Header: NewHeader(
			HeaderDestination, "/queue/ghost",
			HeaderTransaction, "tx2",
			HeaderReceipt, "r-ghost",
		),
	})
	mustHandle(t, s, &Frame{
		Command: CmdAbort,
		Header: NewHeader(
			HeaderTransaction, "tx2",
			HeaderReceipt, "r-abort",
		),
	})
	for _, dest := range sent {
		if dest == "/queue/ghost" {
			t.Fatal("aborted SEND must never settle")
		}
	}
}

func TestTransactionalAckRollbackOnAbort(t *testing.T) {
	s := connect12(t)
	subscribe(t, s, "c", "client")
	ids := deliverN(t, s, "c", 3)

	mustHandle(t, s, &Frame{
		Command: CmdBegin,
		Header:  NewHeader(HeaderTransaction, "t"),
	})
	// Cumulative ACK inside the transaction must not touch the backlog yet.
	mustHandle(t, s, &Frame{
		Command: CmdAck,
		Header: NewHeader(
			HeaderID, ids[2],
			HeaderTransaction, "t",
			HeaderReceipt, "r-ack",
		),
	})
	if s.UnackedCount("c") != 3 {
		t.Fatalf("transactional ACK changed the backlog early: %d", s.UnackedCount("c"))
	}

	mustHandle(t, s, &Frame{
		Command: CmdAbort,
		Header:  NewHeader(HeaderTransaction, "t"),
	})
	if s.UnackedCount("c") != 3 {
		t.Fatalf("ABORT must restore all unacked entries: %d", s.UnackedCount("c"))
	}

	// After rollback the same entries are still ackable outside a transaction.
	mustHandle(t, s, &Frame{
		Command: CmdAck,
		Header:  NewHeader(HeaderID, ids[2]),
	})
	if s.UnackedCount("c") != 0 {
		t.Fatalf("post-abort ACK failed: %d", s.UnackedCount("c"))
	}
}

func TestTransactionalAckCommit(t *testing.T) {
	s := connect12(t)
	subscribe(t, s, "ci", "client-individual")
	ids := deliverN(t, s, "ci", 3)

	mustHandle(t, s, &Frame{
		Command: CmdBegin,
		Header:  NewHeader(HeaderTransaction, "t"),
	})
	mustHandle(t, s, &Frame{
		Command: CmdAck,
		Header: NewHeader(
			HeaderID, ids[1],
			HeaderTransaction, "t",
		),
	})
	mustHandle(t, s, &Frame{
		Command: CmdNack,
		Header: NewHeader(
			HeaderID, ids[2],
			HeaderTransaction, "t",
		),
	})
	if s.UnackedCount("ci") != 3 {
		t.Fatal("buffered ACK/NACK must not settle early")
	}

	out := mustHandle(t, s, &Frame{
		Command: CmdCommit,
		Header:  NewHeader(HeaderTransaction, "t"),
	})
	if s.UnackedCount("ci") != 1 || len(out) != 0 {
		t.Fatalf("commit should leave exactly one entry, got %d (out=%v)",
			s.UnackedCount("ci"), out)
	}
}

func TestCommitFailureIsAtomic(t *testing.T) {
	var sent []string
	s := connect12(t)
	subscribe(t, s, "c", "client")
	ids := deliverN(t, s, "c", 3)

	boom := errors.New("broker unavailable")
	s.OnSend = func(destination string, _ *Frame) error {
		if destination == "/queue/bad" {
			return boom
		}
		sent = append(sent, destination)
		return nil
	}

	mustHandle(t, s, &Frame{
		Command: CmdBegin,
		Header:  NewHeader(HeaderTransaction, "t"),
	})
	// ACK that would clear the whole backlog once committed.
	mustHandle(t, s, &Frame{
		Command: CmdAck,
		Header: NewHeader(
			HeaderID, ids[2],
			HeaderTransaction, "t",
		),
	})
	// The failing SEND is buffered after the ACK.
	mustHandle(t, s, &Frame{
		Command: CmdSend,
		Header: NewHeader(
			HeaderDestination, "/queue/bad",
			HeaderTransaction, "t",
		),
	})

	_, err := s.Handle(&Frame{
		Command: CmdCommit,
		Header:  NewHeader(HeaderTransaction, "t"),
	})
	if !errors.Is(err, boom) {
		t.Fatalf("commit must surface the handler error: %v", err)
	}
	if s.UnackedCount("c") != 3 {
		t.Fatalf("failed commit must not mutate the backlog: %d", s.UnackedCount("c"))
	}
	if len(sent) != 0 {
		t.Fatalf("no SEND may settle on failed commit: %v", sent)
	}
	if len(s.ActiveTransactions()) != 1 {
		t.Fatal("the transaction must remain open for ABORT/retry")
	}

	// After the failed commit the transaction can still be aborted cleanly.
	mustHandle(t, s, &Frame{
		Command: CmdAbort,
		Header:  NewHeader(HeaderTransaction, "t"),
	})
	if s.UnackedCount("c") != 3 {
		t.Fatal("backlog must survive abort after failed commit")
	}
}

func TestUnknownTransactionAndRepeatedBegin(t *testing.T) {
	s := connect12(t)

	if _, err := s.Handle(&Frame{
		Command: CmdSend,
		Header: NewHeader(
			HeaderDestination, "/q",
			HeaderTransaction, "nope",
		),
	}); err == nil {
		t.Fatal("SEND referencing unknown transaction must fail")
	}

	s = connect12(t)
	mustHandle(t, s, &Frame{
		Command: CmdBegin,
		Header:  NewHeader(HeaderTransaction, "t"),
	})
	if _, err := s.Handle(&Frame{
		Command: CmdBegin,
		Header:  NewHeader(HeaderTransaction, "t"),
	}); err == nil {
		t.Fatal("repeated BEGIN with the same id must fail")
	}
	if _, err := s.Handle(&Frame{
		Command: CmdCommit,
		Header:  NewHeader(HeaderTransaction, "missing"),
	}); err == nil {
		t.Fatal("COMMIT of unknown transaction must fail")
	}
}

func TestDisconnectAndCloseRollback(t *testing.T) {
	s := connect12(t)
	subscribe(t, s, "c", "client")
	ids := deliverN(t, s, "c", 2)

	mustHandle(t, s, &Frame{
		Command: CmdBegin,
		Header:  NewHeader(HeaderTransaction, "t"),
	})
	mustHandle(t, s, &Frame{
		Command: CmdAck,
		Header: NewHeader(
			HeaderID, ids[1],
			HeaderTransaction, "t",
		),
	})

	// DISCONNECT discards pending transactions atomically.
	out := mustHandle(t, s, &Frame{
		Command: CmdDisconnect,
		Header:  NewHeader(HeaderReceipt, "bye"),
	})
	if len(out) != 1 || out[0].Command != CmdReceipt {
		t.Fatalf("DISCONNECT must answer with its own receipt: %+v", out)
	}
	if !s.Closed() || len(s.ActiveTransactions()) != 0 {
		t.Fatal("disconnect must close the session and drop transactions")
	}

	// Simulate an abrupt TCP drop on another open session: Close rolls back.
	s2 := connect12(t)
	subscribe(t, s2, "c", "client")
	ids2 := deliverN(t, s2, "c", 2)
	mustHandle(t, s2, &Frame{
		Command: CmdBegin,
		Header:  NewHeader(HeaderTransaction, "t"),
	})
	mustHandle(t, s2, &Frame{
		Command: CmdAck,
		Header: NewHeader(
			HeaderID, ids2[0],
			HeaderTransaction, "t",
		),
	})
	s2.Close()
	if !s2.Closed() || len(s2.ActiveTransactions()) != 0 {
		t.Fatal("Close must discard open transactions")
	}
	if s2.UnackedCount("c") != 2 {
		t.Fatalf("uncommitted ACK must be rolled back on disconnect: %d",
			s2.UnackedCount("c"))
	}
}

func TestImmediateReceiptTiming(t *testing.T) {
	s := connect12(t)
	subscribe(t, s, "c", "client")
	ids := deliverN(t, s, "c", 1)

	out := mustHandle(t, s, &Frame{
		Command: CmdAck,
		Header: NewHeader(
			HeaderID, ids[0],
			HeaderReceipt, "now",
		),
	})
	if len(out) != 1 || out[0].Command != CmdReceipt {
		t.Fatalf("non-transactional ACK must receipt immediately: %+v", out)
	}
	if rid, _ := out[0].Header.Get(HeaderReceiptID); rid != "now" {
		t.Fatalf("receipt-id wrong: %q", rid)
	}
}
