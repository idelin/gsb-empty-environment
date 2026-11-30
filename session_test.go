package qos2_test

import (
	"errors"
	"testing"

	q "prescreen.local/ps-ab5ed0ceb6"
)

func TestQoS2FourWayHandshake(t *testing.T) {
	client := q.NewSession(q.Config{})
	server := q.NewSession(q.Config{})
	msg := testMessage("sensor-1", q.QoS2)

	pub := mustPublish(t, client, msg)
	if len(pub.Out) != 1 || pub.Out[0].Type != q.PUBLISH {
		t.Fatalf("Publish out = %+v, want one PUBLISH", pub.Out)
	}
	id := pub.Out[0].PacketID
	if id == 0 || pub.PacketID != id {
		t.Fatalf("Publish IDs = result:%d packet:%d, want same non-zero", pub.PacketID, id)
	}
	if pub.Out[0].Dup {
		t.Fatal("first PUBLISH must not have DUP set")
	}

	rec := mustHandle(t, server, pub.Out[0])
	assertPayloads(t, rec.Delivered, "sensor-1")
	if p := singlePacket(t, rec.Out, q.PUBREC); p.PacketID != id || p.ReasonCode != q.ReasonSuccess {
		t.Fatalf("PUBREC = %+v", p)
	}

	rel := mustHandle(t, client, rec.Out[0])
	if p := singlePacket(t, rel.Out, q.PUBREL); p.PacketID != id {
		t.Fatalf("PUBREL = %+v", p)
	}

	comp := mustHandle(t, server, rel.Out[0])
	if p := singlePacket(t, comp.Out, q.PUBCOMP); p.PacketID != id || p.ReasonCode != q.ReasonSuccess {
		t.Fatalf("PUBCOMP = %+v", p)
	}
	if server.PendingCount() != 0 {
		t.Fatalf("receiver still latched %d identifiers", server.PendingCount())
	}

	done := mustHandle(t, client, comp.Out[0])
	if len(done.Out) != 0 {
		t.Fatalf("PUBCOMP produced unexpected output: %+v", done.Out)
	}
	if client.InFlightCount() != 0 {
		t.Fatalf("sender still has %d in-flight messages", client.InFlightCount())
	}
	if client.Sender.PacketIDPool().Len() != 0 {
		t.Fatalf("packet identifiers leaked: %d still allocated", client.Sender.PacketIDPool().Len())
	}
}

func TestPUBRECErrorTerminatesWithoutPUBREL(t *testing.T) {
	const rm = 1
	client := q.NewSession(q.Config{PeerReceiveMaximum: rm})

	first := mustPublish(t, client, testMessage("rejected", q.QoS2))
	id := first.Out[0].PacketID

	res := mustHandle(t, client, q.NewAckPacket(q.PUBREC, id, q.ReasonNotAuthorized))
	if len(res.Out) != 0 {
		t.Fatalf("error PUBREC produced output %+v, want none (especially no PUBREL)", res.Out)
	}
	if len(packetsOfType(res.Out, q.PUBREL)) != 0 {
		t.Fatal("error PUBREC must never produce PUBREL")
	}
	if client.InFlightCount() != 0 {
		t.Fatalf("window slot leaked: %d in flight", client.InFlightCount())
	}
	if _, ok := client.Sender.State(id); ok {
		t.Fatalf("packet id %d still tracked after error PUBREC", id)
	}

	// The slot is immediately reusable.
	second := mustPublish(t, client, testMessage("next", q.QoS2))
	if len(second.Out) != 1 || second.Out[0].Type != q.PUBLISH {
		t.Fatalf("second Publish out = %+v, want immediate PUBLISH", second.Out)
	}
	if second.Out[0].PacketID == id {
		t.Fatalf("identifier %d was reused immediately; allocator should be monotonic", id)
	}
	if client.InFlightCount() != 1 {
		t.Fatalf("in flight = %d, want 1", client.InFlightCount())
	}
	assertWindow(t, client, rm)
}

func TestSuccessPUBRECKeepsSlotUntilPUBCOMP(t *testing.T) {
	const rm = 1
	client := q.NewSession(q.Config{PeerReceiveMaximum: rm})

	first := mustPublish(t, client, testMessage("a", q.QoS2))
	firstID := first.Out[0].PacketID

	rel := mustHandle(t, client, q.NewAckPacket(q.PUBREC, firstID, q.ReasonSuccess))
	if p := singlePacket(t, rel.Out, q.PUBREL); p.PacketID != firstID {
		t.Fatalf("PUBREL = %+v", p)
	}
	if state, ok := client.Sender.State(firstID); !ok || state != q.OutboundAwaitingPUBCOMP {
		t.Fatalf("state = %v, %v; want awaiting PUBCOMP", state, ok)
	}
	if client.InFlightCount() != 1 {
		t.Fatalf("successful PUBREC must keep the slot, in flight = %d", client.InFlightCount())
	}

	queued := mustPublish(t, client, testMessage("b", q.QoS2))
	if len(queued.Out) != 0 || queued.PacketID != 0 {
		t.Fatalf("full window should queue b, got %+v", queued)
	}
	if client.QueuedCount() != 1 {
		t.Fatalf("queued = %d, want 1", client.QueuedCount())
	}

	comp := mustHandle(t, client, q.NewAckPacket(q.PUBCOMP, firstID, q.ReasonSuccess))
	if p := singlePacket(t, comp.Out, q.PUBLISH); p.PacketID == 0 || p.Dup {
		t.Fatalf("dequeued PUBLISH = %+v, want new non-zero id", p)
	}
	if client.InFlightCount() != 1 || client.QueuedCount() != 0 {
		t.Fatalf("after release: in flight=%d queued=%d, want 1/0", client.InFlightCount(), client.QueuedCount())
	}
}

func TestErrorPUBRECWhileAwaitingPUBCOMPAlsoTerminates(t *testing.T) {
	client := q.NewSession(q.Config{PeerReceiveMaximum: 1})
	first := mustPublish(t, client, testMessage("a", q.QoS2))
	id := first.Out[0].PacketID

	mustHandle(t, client, q.NewAckPacket(q.PUBREC, id, q.ReasonSuccess))
	res := mustHandle(t, client, q.NewAckPacket(q.PUBREC, id, q.ReasonImplementationSpecificError))
	if len(res.Out) != 0 {
		t.Fatalf("error PUBREC in release phase produced %+v", res.Out)
	}
	if client.InFlightCount() != 0 {
		t.Fatalf("slot leaked: %d", client.InFlightCount())
	}
}

func TestReceiveMaximumDrainsQueueInOrder(t *testing.T) {
	const rm = 2
	client := q.NewSession(q.Config{PeerReceiveMaximum: rm})

	a := mustPublish(t, client, testMessage("a", q.QoS2))
	b := mustPublish(t, client, testMessage("b", q.QoS2))
	c := mustPublish(t, client, testMessage("c", q.QoS2))
	if len(a.Out) != 1 || len(b.Out) != 1 || len(c.Out) != 0 {
		t.Fatalf("first two must send, third must queue: %d/%d/%d packets", len(a.Out), len(b.Out), len(c.Out))
	}
	if client.InFlightCount() != rm || client.QueuedCount() != 1 {
		t.Fatalf("in flight=%d queued=%d, want %d/1", client.InFlightCount(), client.QueuedCount(), rm)
	}
	idA := a.Out[0].PacketID
	idB := b.Out[0].PacketID

	relA := mustHandle(t, client, q.NewAckPacket(q.PUBREC, idA, q.ReasonSuccess))
	if p := singlePacket(t, relA.Out, q.PUBREL); p.PacketID != idA {
		t.Fatalf("PUBREL = %+v", p)
	}
	if client.InFlightCount() != rm {
		t.Fatalf("success PUBLIC kept slot, in flight=%d want %d", client.InFlightCount(), rm)
	}

	compA := mustHandle(t, client, q.NewAckPacket(q.PUBCOMP, idA, q.ReasonSuccess))
	p := singlePacket(t, compA.Out, q.PUBLISH)
	if p.PacketID == 0 || p.Dup || string(p.Payload) != "c" {
		t.Fatalf("dequeued packet = %+v, want fresh c", p)
	}
	if client.InFlightCount() != rm || client.QueuedCount() != 0 {
		t.Fatalf("in flight=%d queued=%d, want %d/0", client.InFlightCount(), client.QueuedCount(), rm)
	}

	// Drain b and c.
	idC := p.PacketID
	mustHandle(t, client, q.NewAckPacket(q.PUBREC, idB, q.ReasonSuccess))
	mustHandle(t, client, q.NewAckPacket(q.PUBCOMP, idB, q.ReasonSuccess))
	mustHandle(t, client, q.NewAckPacket(q.PUBREC, idC, q.ReasonSuccess))
	done := mustHandle(t, client, q.NewAckPacket(q.PUBCOMP, idC, q.ReasonSuccess))
	if len(done.Out) != 0 || client.InFlightCount() != 0 {
		t.Fatalf("final drain: out=%+v in flight=%d", done.Out, client.InFlightCount())
	}
}

func TestReconnectRetransmitsInOriginalOrder(t *testing.T) {
	const rm = 10
	client := q.NewSession(q.Config{PeerReceiveMaximum: rm})

	a := mustPublish(t, client, testMessage("a", q.QoS2))
	b := mustPublish(t, client, testMessage("b", q.QoS2))
	c := mustPublish(t, client, testMessage("c", q.QoS2))
	idA, idB, idC := a.Out[0].PacketID, b.Out[0].PacketID, c.Out[0].PacketID

	// b reaches the release phase, a and c have not received PUBREC.
	relB := mustHandle(t, client, q.NewAckPacket(q.PUBREC, idB, q.ReasonSuccess))
	if p := singlePacket(t, relB.Out, q.PUBREL); p.PacketID != idB {
		t.Fatalf("PUBREL = %+v", p)
	}

	client.Disconnect()
	queued := mustPublish(t, client, testMessage("d", q.QoS2))
	if len(queued.Out) != 0 || queued.PacketID != 0 {
		t.Fatalf("publish while disconnected must queue, got %+v", queued)
	}

	out, err := client.Connect(false, rm)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 4 {
		t.Fatalf("reconnect emitted %d packets, want 4: %+v", len(out), out)
	}
	if out[0].Type != q.PUBLISH || out[0].PacketID != idA || !out[0].Dup {
		t.Fatalf("out[0] = %+v, want DUP PUBLISH a(%d)", out[0], idA)
	}
	if out[1].Type != q.PUBREL || out[1].PacketID != idB {
		t.Fatalf("out[1] = %+v, want PUBREL b(%d)", out[1], idB)
	}
	if out[2].Type != q.PUBLISH || out[2].PacketID != idC || !out[2].Dup {
		t.Fatalf("out[2] = %+v, want DUP PUBLISH c(%d)", out[2], idC)
	}
	if out[3].Type != q.PUBLISH || out[3].Dup || string(out[3].Payload) != "d" {
		t.Fatalf("out[3] = %+v, want fresh PUBLISH d", out[3])
	}
	if client.QueuedCount() != 0 || client.InFlightCount() != 4 {
		t.Fatalf("after reconnect in flight=%d queued=%d, want 4/0", client.InFlightCount(), client.QueuedCount())
	}
}

func TestReconnectAfterDeliveryDoesNotRedeliver(t *testing.T) {
	const rm = 1
	client := q.NewSession(q.Config{PeerReceiveMaximum: rm})
	server := q.NewSession(q.Config{ReceiveMaximum: rm})

	pub := mustPublish(t, client, testMessage("once", q.QoS2))
	id := pub.Out[0].PacketID
	first := mustHandle(t, server, pub.Out[0])
	assertPayloads(t, first.Delivered, "once")
	if server.PendingCount() != 1 {
		t.Fatalf("receiver pending = %d, want 1", server.PendingCount())
	}

	// PUBREC is lost; both sides disconnect and resume with CleanStart=false.
	client.Disconnect()
	server.Disconnect()
	out, err := client.Connect(false, rm)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := server.Connect(false, rm); err != nil {
		t.Fatal(err)
	}
	if len(out) != 1 || out[0].Type != q.PUBLISH || !out[0].Dup || out[0].PacketID != id {
		t.Fatalf("reconnect retransmission = %+v, want DUP PUBLISH %d", out, id)
	}

	second := mustHandle(t, server, out[0])
	if len(second.Delivered) != 0 {
		t.Fatalf("DUP=1 after reconnect was delivered again: %+v", second.Delivered)
	}
	if p := singlePacket(t, second.Out, q.PUBREC); p.PacketID != id {
		t.Fatalf("PUBREC = %+v", p)
	}

	rel := mustHandle(t, client, second.Out[0])
	comp := mustHandle(t, server, rel.Out[0])
	mustHandle(t, client, comp.Out[0])
	if server.PendingCount() != 0 || client.InFlightCount() != 0 {
		t.Fatalf("end state pending=%d in flight=%d", server.PendingCount(), client.InFlightCount())
	}
}

func TestReconnectAfterLostPUBCOMPCompletesWithPUBREL(t *testing.T) {
	const rm = 1
	client := q.NewSession(q.Config{PeerReceiveMaximum: rm})
	server := q.NewSession(q.Config{ReceiveMaximum: rm})

	pub := mustPublish(t, client, testMessage("release", q.QoS2))
	id := pub.Out[0].PacketID
	rec := mustHandle(t, server, pub.Out[0])
	rel := mustHandle(t, client, rec.Out[0])
	if p := singlePacket(t, rel.Out, q.PUBREL); p.PacketID != id {
		t.Fatalf("PUBREL = %+v", p)
	}

	// PUBREL is lost, so the server is still latched and the client still owns
	// the window slot in AwaitingPUBCOMP.
	client.Disconnect()
	server.Disconnect()
	out, err := client.Connect(false, rm)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := server.Connect(false, rm); err != nil {
		t.Fatal(err)
	}
	if len(out) != 1 || out[0].Type != q.PUBREL || out[0].PacketID != id {
		t.Fatalf("reconnect retransmission = %+v, want PUBREL %d", out, id)
	}

	comp := mustHandle(t, server, out[0])
	if p := singlePacket(t, comp.Out, q.PUBCOMP); p.PacketID != id || p.ReasonCode != q.ReasonSuccess {
		t.Fatalf("PUBCOMP = %+v", p)
	}
	mustHandle(t, client, comp.Out[0])
	if server.PendingCount() != 0 || client.InFlightCount() != 0 {
		t.Fatalf("end state pending=%d in flight=%d", server.PendingCount(), client.InFlightCount())
	}
}

func TestCleanStartClearsEverything(t *testing.T) {
	client := q.NewSession(q.Config{PeerReceiveMaximum: 1, ReceiveMaximum: 1})

	first := mustPublish(t, client, testMessage("old-out", q.QoS2))
	oldID := first.Out[0].PacketID
	queued := mustPublish(t, client, testMessage("old-queued", q.QoS2))
	if len(queued.Out) != 0 {
		t.Fatalf("second message should be queued, got %+v", queued.Out)
	}

	in := mustHandle(t, client, q.NewPublishPacket(41, testMessage("old-in", q.QoS2), false))
	assertPayloads(t, in.Delivered, "old-in")
	if client.PendingCount() != 1 {
		t.Fatalf("pending = %d, want 1", client.PendingCount())
	}

	client.Disconnect()
	out, err := client.Connect(true, 1)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 0 {
		t.Fatalf("clean start retransmitted %+v, want nothing", out)
	}
	if client.InFlightCount() != 0 || client.QueuedCount() != 0 || client.PendingCount() != 0 {
		t.Fatalf("old state survived clean start: in flight=%d queued=%d pending=%d",
			client.InFlightCount(), client.QueuedCount(), client.PendingCount())
	}
	if _, ok := client.Sender.State(oldID); ok {
		t.Fatalf("old packet id %d survived clean start", oldID)
	}

	fresh := mustPublish(t, client, testMessage("new", q.QoS2))
	if len(fresh.Out) != 1 || fresh.Out[0].Dup || fresh.Out[0].PacketID != 1 {
		t.Fatalf("fresh publish after clean start = %+v, want PUBLISH id=1", fresh.Out)
	}
}

func TestQoS1UsesSameWindow(t *testing.T) {
	client := q.NewSession(q.Config{PeerReceiveMaximum: 1})

	a := mustPublish(t, client, testMessage("a", q.QoS1))
	idA := a.Out[0].PacketID
	b := mustPublish(t, client, testMessage("b", q.QoS1))
	if len(b.Out) != 0 || client.QueuedCount() != 1 {
		t.Fatalf("QoS1 b should queue behind a: out=%+v queued=%d", b.Out, client.QueuedCount())
	}

	// Failure reason codes are terminal for QoS 1 too.
	res := mustHandle(t, client, q.NewAckPacket(q.PUBACK, idA, q.ReasonQuotaExceeded))
	if len(res.Out) != 1 || res.Out[0].Type != q.PUBLISH || string(res.Out[0].Payload) != "b" {
		t.Fatalf("PUBACK release did not dequeue b: %+v", res.Out)
	}
	if client.InFlightCount() != 1 {
		t.Fatalf("in flight = %d, want 1", client.InFlightCount())
	}
}

func TestInvalidAcksDoNotLeakOrRelease(t *testing.T) {
	client := q.NewSession(q.Config{PeerReceiveMaximum: 1})
	first := mustPublish(t, client, testMessage("a", q.QoS2))
	id := first.Out[0].PacketID

	_, err := client.Handle(q.NewAckPacket(q.PUBCOMP, id, q.ReasonSuccess))
	if !errors.Is(err, q.ErrInvalidOutboundState) {
		t.Fatalf("PUBCOMP before PUBREC err = %v, want ErrInvalidOutboundState", err)
	}
	if client.InFlightCount() != 1 {
		t.Fatalf("invalid PUBCOMP released the slot: %d", client.InFlightCount())
	}

	_, err = client.Handle(q.NewAckPacket(q.PUBACK, id, q.ReasonSuccess))
	if !errors.Is(err, q.ErrInvalidOutboundState) {
		t.Fatalf("PUBACK for QoS2 err = %v, want ErrInvalidOutboundState", err)
	}
	if client.InFlightCount() != 1 {
		t.Fatalf("invalid PUBACK released the slot: %d", client.InFlightCount())
	}
}
