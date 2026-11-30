package qos2_test

import (
	"errors"
	"testing"

	q "prescreen.local/ps-ab5ed0ceb6"
)

func TestReceiverDuplicatePUBLISHIsNotRedelivered(t *testing.T) {
	r := q.NewReceiver()
	msg := testMessage("exactly-once", q.QoS2)
	pub := q.NewPublishPacket(7, msg, false)

	out, delivered, err := r.HandlePublish(pub)
	if err != nil {
		t.Fatal(err)
	}
	assertPayloads(t, delivered, "exactly-once")
	if p := singlePacket(t, out, q.PUBREC); p.PacketID != 7 {
		t.Fatalf("PUBREC = %+v", p)
	}
	if r.PendingCount() != 1 {
		t.Fatalf("pending = %d, want 1", r.PendingCount())
	}

	// A retransmission before PUBREL must only re-acknowledge.
	dup := q.NewPublishPacket(7, testMessage("different-payload", q.QoS2), true)
	out, delivered, err = r.HandlePublish(dup)
	if err != nil {
		t.Fatal(err)
	}
	if len(delivered) != 0 {
		t.Fatalf("duplicate PUBLISH was delivered again: %+v", delivered)
	}
	if p := singlePacket(t, out, q.PUBREC); p.PacketID != 7 {
		t.Fatalf("duplicate PUBREC = %+v", p)
	}
	if r.PendingCount() != 1 {
		t.Fatalf("pending = %d, want 1", r.PendingCount())
	}

	out, err = r.HandlePUBREL(q.NewAckPacket(q.PUBREL, 7, q.ReasonSuccess))
	if err != nil {
		t.Fatal(err)
	}
	if p := singlePacket(t, out, q.PUBCOMP); p.PacketID != 7 || p.ReasonCode != q.ReasonSuccess {
		t.Fatalf("PUBCOMP = %+v", p)
	}
	if r.PendingCount() != 0 {
		t.Fatalf("pending = %d after PUBREL, want 0", r.PendingCount())
	}

	// A duplicate PUBREL is answered with Packet Identifier not found, but does
	// not resurrect or redeliver the message.
	out, err = r.HandlePUBREL(q.NewAckPacket(q.PUBREL, 7, q.ReasonSuccess))
	if err != nil {
		t.Fatal(err)
	}
	if p := singlePacket(t, out, q.PUBCOMP); p.ReasonCode != q.ReasonPacketIdentifierNotFound {
		t.Fatalf("duplicate PUBREL PUBCOMP = %+v, want 0x92", p)
	}
	if r.PendingCount() != 0 {
		t.Fatalf("pending = %d, want 0", r.PendingCount())
	}
}

func TestReceiverCleanStartClearsLatch(t *testing.T) {
	r := q.NewReceiver()
	_, delivered, err := r.HandlePublish(q.NewPublishPacket(9, testMessage("before", q.QoS2), false))
	if err != nil {
		t.Fatal(err)
	}
	assertPayloads(t, delivered, "before")
	r.Disconnect()

	r.Connect(false)
	if r.PendingCount() != 1 {
		t.Fatalf("CleanStart=false lost latch: %d", r.PendingCount())
	}
	_, delivered, err = r.HandlePublish(q.NewPublishPacket(9, testMessage("dup", q.QoS2), true))
	if err != nil {
		t.Fatal(err)
	}
	if len(delivered) != 0 {
		t.Fatalf("resume delivered duplicate: %+v", delivered)
	}

	r.Disconnect()
	r.Connect(true)
	if r.PendingCount() != 0 {
		t.Fatalf("CleanStart=true kept %d latched ids", r.PendingCount())
	}
	_, delivered, err = r.HandlePublish(q.NewPublishPacket(9, testMessage("new-session", q.QoS2), true))
	if err != nil {
		t.Fatal(err)
	}
	assertPayloads(t, delivered, "new-session")
}

func TestInboundReceiveMaximum(t *testing.T) {
	server := q.NewSession(q.Config{ReceiveMaximum: 1})

	first := mustHandle(t, server, q.NewPublishPacket(1, testMessage("one", q.QoS2), false))
	assertPayloads(t, first.Delivered, "one")
	if server.PendingCount() != 1 {
		t.Fatalf("pending = %d, want 1", server.PendingCount())
	}

	res, err := server.Handle(q.NewPublishPacket(2, testMessage("two", q.QoS2), false))
	if !errors.Is(err, q.ErrReceiveMaximumExceeded) {
		t.Fatalf("second PUBLISH err = %v, want ErrReceiveMaximumExceeded", err)
	}
	if len(res.Delivered) != 0 {
		t.Fatalf("over-window message delivered: %+v", res.Delivered)
	}
	if p := singlePacket(t, res.Out, q.DISCONNECT); p.ReasonCode != q.ReasonReceiveMaximumExceeded {
		t.Fatalf("DISCONNECT = %+v, want 0x93", p)
	}

	rel := mustHandle(t, server, q.NewAckPacket(q.PUBREL, 1, q.ReasonSuccess))
	if p := singlePacket(t, rel.Out, q.PUBCOMP); p.ReasonCode != q.ReasonSuccess {
		t.Fatalf("PUBCOMP = %+v", p)
	}
	if server.PendingCount() != 0 {
		t.Fatalf("pending = %d, want 0", server.PendingCount())
	}

	retry := mustHandle(t, server, q.NewPublishPacket(2, testMessage("two", q.QoS2), true))
	assertPayloads(t, retry.Delivered, "two")
	if p := singlePacket(t, retry.Out, q.PUBREC); p.PacketID != 2 {
		t.Fatalf("PUBREC = %+v", p)
	}
}

func TestReceiverQoS1DeliversAndAcks(t *testing.T) {
	r := q.NewReceiver()
	out, delivered, err := r.HandlePublish(q.NewPublishPacket(3, testMessage("q1", q.QoS1), false))
	if err != nil {
		t.Fatal(err)
	}
	assertPayloads(t, delivered, "q1")
	if p := singlePacket(t, out, q.PUBACK); p.PacketID != 3 || p.ReasonCode != q.ReasonSuccess {
		t.Fatalf("PUBACK = %+v", p)
	}
	if r.PendingCount() != 0 {
		t.Fatalf("QoS1 must not latch, pending=%d", r.PendingCount())
	}
}
