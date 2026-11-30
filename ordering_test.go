package qos2_test

import (
	"testing"

	q "prescreen.local/ps-ab5ed0ceb6"
)

func TestOutOfOrderAcknowledgementsNeverLeak(t *testing.T) {
	const rm = 3
	client := q.NewSession(q.Config{PeerReceiveMaximum: rm})

	a := mustPublish(t, client, testMessage("a", q.QoS2))
	b := mustPublish(t, client, testMessage("b", q.QoS2))
	c := mustPublish(t, client, testMessage("c", q.QoS2))
	d := mustPublish(t, client, testMessage("d", q.QoS2))
	if len(d.Out) != 0 {
		t.Fatalf("d should be queued: %+v", d.Out)
	}
	idA, idB, idC := a.Out[0].PacketID, b.Out[0].PacketID, c.Out[0].PacketID
	assertWindow(t, client, rm)

	// C succeeds first.
	relC := mustHandle(t, client, q.NewAckPacket(q.PUBREC, idC, q.ReasonSuccess))
	singlePacket(t, relC.Out, q.PUBREL)
	assertWindow(t, client, rm)

	// A is rejected; its slot immediately admits D.
	rejA := mustHandle(t, client, q.NewAckPacket(q.PUBREC, idA, q.ReasonNotAuthorized))
	pD := singlePacket(t, rejA.Out, q.PUBLISH)
	if string(pD.Payload) != "d" || pD.Dup {
		t.Fatalf("dequeued D = %+v", pD)
	}
	idD := pD.PacketID
	if client.InFlightCount() != rm || client.QueuedCount() != 0 {
		t.Fatalf("after A rejection: in flight=%d queued=%d, want %d/0", client.InFlightCount(), client.QueuedCount(), rm)
	}
	assertWindow(t, client, rm)

	// Terminal acks arrive out of order relative to send order.
	compC := mustHandle(t, client, q.NewAckPacket(q.PUBCOMP, idC, q.ReasonSuccess))
	if len(compC.Out) != 0 {
		t.Fatalf("C completion unexpectedly emitted %+v", compC.Out)
	}
	relB := mustHandle(t, client, q.NewAckPacket(q.PUBREC, idB, q.ReasonSuccess))
	singlePacket(t, relB.Out, q.PUBREL)
	mustHandle(t, client, q.NewAckPacket(q.PUBCOMP, idB, q.ReasonSuccess))
	relD := mustHandle(t, client, q.NewAckPacket(q.PUBREC, idD, q.ReasonSuccess))
	singlePacket(t, relD.Out, q.PUBREL)
	done := mustHandle(t, client, q.NewAckPacket(q.PUBCOMP, idD, q.ReasonSuccess))

	if len(done.Out) != 0 || client.InFlightCount() != 0 || client.QueuedCount() != 0 {
		t.Fatalf("end state out=%+v in flight=%d queued=%d", done.Out, client.InFlightCount(), client.QueuedCount())
	}
	assertWindow(t, client, rm)
}

func TestIncreasingReceiveMaximumDrainsQueue(t *testing.T) {
	client := q.NewSession(q.Config{PeerReceiveMaximum: 1})
	mustPublish(t, client, testMessage("a", q.QoS2))
	mustPublish(t, client, testMessage("b", q.QoS2))
	mustPublish(t, client, testMessage("c", q.QoS2))
	if client.InFlightCount() != 1 || client.QueuedCount() != 2 {
		t.Fatalf("initial = %d/%d, want 1/2", client.InFlightCount(), client.QueuedCount())
	}

	out, err := client.SetPeerReceiveMaximum(3)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 2 {
		t.Fatalf("window increase emitted %d packets, want 2: %+v", len(out), out)
	}
	if out[0].Type != q.PUBLISH || string(out[0].Payload) != "b" ||
		out[1].Type != q.PUBLISH || string(out[1].Payload) != "c" {
		t.Fatalf("dequeue order = %+v, want b then c", out)
	}
	if client.InFlightCount() != 3 || client.QueuedCount() != 0 {
		t.Fatalf("after increase = %d/%d, want 3/0", client.InFlightCount(), client.QueuedCount())
	}
}

func TestPUBRECBelowErrorBoundaryIsSuccess(t *testing.T) {
	client := q.NewSession(q.Config{PeerReceiveMaximum: 1})
	pub := mustPublish(t, client, testMessage("a", q.QoS2))
	id := pub.Out[0].PacketID

	// 0x10 (No matching subscribers) is still a success reason code.
	res := mustHandle(t, client, q.NewAckPacket(q.PUBREC, id, q.ReasonNoMatchingSubscribers))
	if p := singlePacket(t, res.Out, q.PUBREL); p.PacketID != id {
		t.Fatalf("PUBREL = %+v", p)
	}
	if state, ok := client.Sender.State(id); !ok || state != q.OutboundAwaitingPUBCOMP {
		t.Fatalf("state = %v, %v; want awaiting PUBCOMP", state, ok)
	}
}
