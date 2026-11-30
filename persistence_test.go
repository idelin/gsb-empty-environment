package qos2_test

import (
	"bytes"
	"testing"

	q "prescreen.local/ps-ab5ed0ceb6"
)

func TestSnapshotRoundTripPreservesSession(t *testing.T) {
	client := q.NewSession(q.Config{PeerReceiveMaximum: 2, ReceiveMaximum: 3})

	a := mustPublish(t, client, testMessage("a", q.QoS2))
	b := mustPublish(t, client, testMessage("b", q.QoS2))
	c := mustPublish(t, client, testMessage("c", q.QoS2))
	if len(a.Out) != 1 || len(b.Out) != 1 || len(c.Out) != 0 {
		t.Fatalf("unexpected initial sends: %d/%d/%d", len(a.Out), len(b.Out), len(c.Out))
	}
	idA := a.Out[0].PacketID
	idB := b.Out[0].PacketID
	mustHandle(t, client, q.NewAckPacket(q.PUBREC, idA, q.ReasonSuccess))
	in := mustHandle(t, client, q.NewPublishPacket(50, testMessage("latched", q.QoS2), false))
	assertPayloads(t, in.Delivered, "latched")

	var buf bytes.Buffer
	if err := client.Save(&buf); err != nil {
		t.Fatal(err)
	}

	restored := q.NewSession(q.Config{StartDisconnected: true})
	if err := restored.Load(&buf); err != nil {
		t.Fatal(err)
	}
	if restored.InFlightCount() != 2 || restored.QueuedCount() != 1 || restored.PendingCount() != 1 {
		t.Fatalf("restored counts = %d/%d/%d, want 2/1/1",
			restored.InFlightCount(), restored.QueuedCount(), restored.PendingCount())
	}
	if state, ok := restored.Sender.State(idA); !ok || state != q.OutboundAwaitingPUBCOMP {
		t.Fatalf("restored A state = %v, %v", state, ok)
	}
	if state, ok := restored.Sender.State(idB); !ok || state != q.OutboundAwaitingPUBREC {
		t.Fatalf("restored B state = %v, %v", state, ok)
	}

	// The latched inbound transaction must survive restore and not redeliver.
	dup := mustHandle(t, restored, q.NewPublishPacket(50, testMessage("dup", q.QoS2), true))
	if len(dup.Delivered) != 0 {
		t.Fatalf("restored latch redelivered: %+v", dup.Delivered)
	}
	if p := singlePacket(t, dup.Out, q.PUBREC); p.PacketID != 50 {
		t.Fatalf("PUBREC = %+v", p)
	}

	restored.Disconnect()
	out, err := restored.Connect(false, 2)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 2 {
		t.Fatalf("reconnect after restore emitted %d packets, want 2: %+v", len(out), out)
	}
	if out[0].Type != q.PUBREL || out[0].PacketID != idA {
		t.Fatalf("out[0] = %+v, want PUBREL A", out[0])
	}
	if out[1].Type != q.PUBLISH || out[1].PacketID != idB || !out[1].Dup {
		t.Fatalf("out[1] = %+v, want DUP PUBLISH B", out[1])
	}
	if restored.QueuedCount() != 1 {
		t.Fatalf("queued after reconnect = %d, want 1 (window full)", restored.QueuedCount())
	}
}

func TestMarshalBinaryRoundTrip(t *testing.T) {
	client := q.NewSession(q.Config{PeerReceiveMaximum: 1})
	mustPublish(t, client, testMessage("a", q.QoS2))

	data, err := client.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	restored := q.NewSession(q.Config{StartDisconnected: true})
	if err := restored.UnmarshalBinary(data); err != nil {
		t.Fatal(err)
	}
	if restored.InFlightCount() != 1 || restored.PeerReceiveMaximum() != 1 {
		t.Fatalf("restored = %d/%d, want 1/1", restored.InFlightCount(), restored.PeerReceiveMaximum())
	}

	var bad q.SessionState
	bad.Version = 99
	if err := restored.Restore(bad); err == nil {
		t.Fatal("unsupported snapshot version was accepted")
	}
}

func TestRestoreRequiresConnectAndRetransmitBeforeNewWork(t *testing.T) {
	client := q.NewSession(q.Config{PeerReceiveMaximum: 10})
	old := mustPublish(t, client, testMessage("old", q.QoS2))
	oldID := old.Out[0].PacketID

	restored := q.NewSession()
	if err := restored.Restore(client.Snapshot()); err != nil {
		t.Fatal(err)
	}
	if restored.Connected() {
		t.Fatal("restored session must start disconnected")
	}

	// Publishing before Connect must not skip the unacknowledged PUBLISH.
	queued, err := restored.Publish(testMessage("new", q.QoS2))
	if err != nil {
		t.Fatal(err)
	}
	if len(queued.Out) != 0 || queued.PacketID != 0 {
		t.Fatalf("publish before reconnect emitted %+v, want queueing", queued)
	}

	out, err := restored.Connect(false, 10)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 2 {
		t.Fatalf("reconnect emitted %d packets, want 2: %+v", len(out), out)
	}
	if out[0].Type != q.PUBLISH || out[0].PacketID != oldID || !out[0].Dup {
		t.Fatalf("out[0] = %+v, want DUP PUBLISH old", out[0])
	}
	if out[1].Type != q.PUBLISH || out[1].Dup || string(out[1].Payload) != "new" {
		t.Fatalf("out[1] = %+v, want fresh PUBLISH new", out[1])
	}
}
