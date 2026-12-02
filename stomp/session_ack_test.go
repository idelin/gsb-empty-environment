package stomp

import (
	"bytes"
	"testing"
)

func mustHandle(t *testing.T, s *Session, f *Frame) []*Frame {
	t.Helper()
	out, err := s.Handle(f)
	if err != nil {
		t.Fatalf("handle %s: %v", f.Command, err)
	}
	return out
}

func connect12(t *testing.T) *Session {
	t.Helper()
	s := NewSession()
	out, err := s.Handle(&Frame{
		Command: CmdConnect,
		Header: NewHeader(
			HeaderHost, "gateway",
			HeaderAcceptVersion, "1.1,1.2",
		),
	})
	if err != nil {
		t.Fatalf("connect: %v", err)
	}
	if len(out) != 1 || out[0].Command != CmdConnected {
		t.Fatalf("unexpected connect response: %+v", out)
	}
	if v, _ := out[0].Header.Get(HeaderVersion); v != "1.2" {
		t.Fatalf("negotiated version: %q", v)
	}
	return s
}

func subscribe(t *testing.T, s *Session, id, ack string) {
	t.Helper()
	h := NewHeader(HeaderID, id, HeaderDestination, "/queue/"+id)
	if ack != "" {
		h.Set(HeaderAck, ack)
	}
	mustHandle(t, s, &Frame{Command: CmdSubscribe, Header: h})
}

func deliverN(t *testing.T, s *Session, subID string, n int) []string {
	t.Helper()
	ackIDs := make([]string, 0, n)
	for i := 0; i < n; i++ {
		f, err := s.Deliver(&Message{
			SubscriptionID: subID,
			MessageID:      subID + "-msg-" + itoa(i),
			Destination:    "/queue/" + subID,
			Body:           []byte("payload-" + itoa(i)),
		})
		if err != nil {
			t.Fatalf("deliver %d: %v", i, err)
		}
		if ack, ok := f.Header.Get(HeaderAck); ok {
			ackIDs = append(ackIDs, ack)
		}
	}
	return ackIDs
}

func TestConnectNegotiationAndGating(t *testing.T) {
	s := NewSession()

	// Frames before CONNECT are rejected fatally.
	if _, err := s.Handle(&Frame{Command: CmdSend, Header: NewHeader(HeaderDestination, "/q")}); err == nil {
		t.Fatal("frame before CONNECT must fail")
	}

	s = NewSession()
	_, err := s.Handle(&Frame{Command: CmdConnect, Header: NewHeader()})
	if err == nil {
		t.Fatal("CONNECT without host must fail")
	}

	s = NewSession()
	out, err := s.Handle(&Frame{
		Command: CmdStomp,
		Header: NewHeader(
			HeaderHost, "gw",
			HeaderAcceptVersion, "1.0,1.1",
		),
	})
	if err == nil || !s.Closed() {
		t.Fatalf("unsupported version must close the session: %v", err)
	}
	if len(out) != 1 || out[0].Command != CmdError {
		t.Fatalf("expected ERROR frame, got %+v", out)
	}
}

func TestAutoModeKeepsNoBacklog(t *testing.T) {
	s := connect12(t)
	subscribe(t, s, "auto", "auto")

	frame, err := s.Deliver(&Message{
		SubscriptionID: "auto",
		MessageID:      "m1",
		Destination:    "/queue/auto",
		Body:           []byte("x"),
	})
	if err != nil {
		t.Fatalf("deliver: %v", err)
	}
	if frame.Header.Has(HeaderAck) {
		t.Fatal("auto-mode MESSAGE must not carry an ack header")
	}
	if s.UnackedCount("auto") != 0 {
		t.Fatal("auto-mode subscriptions must keep no backlog")
	}
}

func TestClientModeCumulativeAck(t *testing.T) {
	s := connect12(t)
	subscribe(t, s, "c", "client")
	ids := deliverN(t, s, "c", 4)
	if s.UnackedCount("c") != 4 {
		t.Fatalf("backlog size: %d", s.UnackedCount("c"))
	}

	// ACK of the third message clears messages 1..3 cumulatively.
	mustHandle(t, s, &Frame{
		Command: CmdAck,
		Header:  NewHeader(HeaderID, ids[2]),
	})
	if s.UnackedCount("c") != 1 {
		t.Fatalf("cumulative ack left %d entries", s.UnackedCount("c"))
	}

	// ACKing an unknown id is a fatal protocol error on a fresh session.
	bad := connect12(t)
	subscribe(t, bad, "x", "client")
	deliverN(t, bad, "x", 1)
	if _, err := bad.Handle(&Frame{
		Command: CmdAck,
		Header:  NewHeader(HeaderID, "does-not-exist"),
	}); err == nil || !bad.Closed() {
		t.Fatal("unknown ack id must fail")
	}

	// The surviving entry is still ackable.
	mustHandle(t, s, &Frame{
		Command: CmdAck,
		Header:  NewHeader(HeaderID, ids[3]),
	})
	if s.UnackedCount("c") != 0 {
		t.Fatalf("backlog should be empty: %d", s.UnackedCount("c"))
	}
}

func TestClientIndividualModeSingleAck(t *testing.T) {
	s := connect12(t)
	subscribe(t, s, "ci", "client-individual")
	ids := deliverN(t, s, "ci", 3)

	mustHandle(t, s, &Frame{
		Command: CmdAck,
		Header:  NewHeader(HeaderID, ids[1]),
	})
	if s.UnackedCount("ci") != 2 {
		t.Fatalf("individual ack must remove one entry, got %d", s.UnackedCount("ci"))
	}

	// Remaining entries are the first and third message.
	mustHandle(t, s, &Frame{
		Command: CmdAck,
		Header:  NewHeader(HeaderID, ids[0]),
	})
	mustHandle(t, s, &Frame{
		Command: CmdAck,
		Header:  NewHeader(HeaderID, ids[2]),
	})
	if s.UnackedCount("ci") != 0 {
		t.Fatalf("backlog should be empty: %d", s.UnackedCount("ci"))
	}
}

func TestNackCumulativeAndIndividual(t *testing.T) {
	var nacked []string
	s := connect12(t)
	s.OnNack = func(subID string, msgs []*UnackedMessage) error {
		for _, msg := range msgs {
			nacked = append(nacked, msg.AckID)
		}
		return nil
	}
	subscribe(t, s, "c", "client")
	clientIDs := deliverN(t, s, "c", 3)

	mustHandle(t, s, &Frame{
		Command: CmdNack,
		Header:  NewHeader(HeaderID, clientIDs[1]),
	})
	if len(nacked) != 2 || nacked[0] != clientIDs[0] || nacked[1] != clientIDs[1] {
		t.Fatalf("cumulative NACK affected wrong entries: %v", nacked)
	}
	if s.UnackedCount("c") != 1 {
		t.Fatalf("NACK must also remove entries from the backlog: %d", s.UnackedCount("c"))
	}

	subscribe(t, s, "ci", "client-individual")
	indIDs := deliverN(t, s, "ci", 2)
	nacked = nil
	mustHandle(t, s, &Frame{
		Command: CmdNack,
		Header:  NewHeader(HeaderID, indIDs[0]),
	})
	if len(nacked) != 1 || nacked[0] != indIDs[0] {
		t.Fatalf("individual NACK affected wrong entries: %v", nacked)
	}
	if s.UnackedCount("ci") != 1 {
		t.Fatalf("individual NACK must remove one entry: %d", s.UnackedCount("ci"))
	}
}

func TestIndependentSubscriptionBacklogs(t *testing.T) {
	s := connect12(t)
	subscribe(t, s, "a", "client")
	subscribe(t, s, "b", "client")
	aIDs := deliverN(t, s, "a", 3)
	bIDs := deliverN(t, s, "b", 2)

	mustHandle(t, s, &Frame{
		Command: CmdAck,
		Header:  NewHeader(HeaderID, aIDs[2]),
	})
	if s.UnackedCount("a") != 0 || s.UnackedCount("b") != 2 {
		t.Fatalf("ack must not cross subscriptions: a=%d b=%d",
			s.UnackedCount("a"), s.UnackedCount("b"))
	}

	// Ids are globally unique and never reused.
	seen := map[string]bool{}
	for _, id := range append(append([]string{}, aIDs...), bIDs...) {
		if seen[id] {
			t.Fatalf("ack id reused: %s", id)
		}
		seen[id] = true
	}

	// Unsubscribe drops the whole backlog without touching other subscriptions.
	mustHandle(t, s, &Frame{
		Command: CmdUnsubscribe,
		Header:  NewHeader(HeaderID, "b"),
	})
	if s.UnackedCount("b") != 0 || s.UnackedCount("a") != 0 {
		t.Fatal("unsubscribe must drop its own backlog")
	}

	// Delivered MESSAGE frames carry the required STOMP 1.2 headers.
	frame, err := s.Deliver(&Message{
		SubscriptionID: "a",
		MessageID:      "mx",
		Destination:    "/queue/a",
		Body:           []byte{0, 1, 0},
	})
	if err != nil {
		t.Fatalf("deliver: %v", err)
	}
	if sub, _ := frame.Header.Get(HeaderSubscription); sub != "a" {
		t.Fatalf("subscription header: %q", sub)
	}
	if mid, _ := frame.Header.Get(HeaderMessageID); mid != "mx" {
		t.Fatalf("message-id header: %q", mid)
	}
	if !bytes.Equal(frame.Body, []byte{0, 1, 0}) {
		t.Fatalf("binary delivery body corrupted: %v", frame.Body)
	}
}
