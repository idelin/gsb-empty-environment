package qos2_test

import (
	"errors"
	"testing"

	q "prescreen.local/ps-ab5ed0ceb6"
)

func TestInspectionViewsAndReset(t *testing.T) {
	client := q.NewSession(q.Config{PeerReceiveMaximum: 2, ReceiveMaximum: 2})
	mustPublish(t, client, testMessage("a", q.QoS2))
	mustPublish(t, client, testMessage("b", q.QoS2))
	mustPublish(t, client, testMessage("c", q.QoS2))

	if client.PeerReceiveMaximum() != 2 || client.LocalReceiveMaximum() != 2 {
		t.Fatalf("receive maximums = %d/%d", client.PeerReceiveMaximum(), client.LocalReceiveMaximum())
	}
	if got := client.Sender.AvailableWindow(); got != 0 {
		t.Fatalf("available window = %d, want 0", got)
	}
	inflight := client.Sender.InFlight()
	if len(inflight) != 2 || string(inflight[0].Message.Payload) != "a" || string(inflight[1].Message.Payload) != "b" {
		t.Fatalf("in-flight view = %+v, want a,b", inflight)
	}
	queued := client.Sender.QueuedMessages()
	if len(queued) != 1 || string(queued[0].Payload) != "c" {
		t.Fatalf("queued view = %+v, want c", queued)
	}
	if client.Sender.PacketIDPool().Len() != 2 {
		t.Fatalf("pool len = %d, want 2", client.Sender.PacketIDPool().Len())
	}

	in := mustHandle(t, client, q.NewPublishPacket(88, testMessage("latched", q.QoS2), false))
	assertPayloads(t, in.Delivered, "latched")
	if ids := client.Receiver.PendingPacketIDs(); len(ids) != 1 || ids[0] != 88 {
		t.Fatalf("pending ids = %v, want [88]", ids)
	}
	pending := client.Receiver.Pending()
	if len(pending) != 1 || string(pending[0].Message.Payload) != "latched" {
		t.Fatalf("pending view = %+v", pending)
	}

	client.Disconnect()
	if client.Connected() {
		t.Fatal("Connected true after Disconnect")
	}
	client.Sender.Reset()
	client.Receiver.Reset()
	if !client.Connected() || client.InFlightCount() != 0 || client.QueuedCount() != 0 || client.PendingCount() != 0 {
		t.Fatalf("Reset left state connected=%v in flight=%d queued=%d pending=%d",
			client.Connected(), client.InFlightCount(), client.QueuedCount(), client.PendingCount())
	}
	if client.Sender.PacketIDPool().Len() != 0 {
		t.Fatalf("Reset left %d packet ids allocated", client.Sender.PacketIDPool().Len())
	}
}

func TestValidationAndUnsupportedPackets(t *testing.T) {
	client := q.NewSession()
	if _, err := client.Publish(q.Message{Topic: "bad", QoS: q.QoS(3)}); !errors.Is(err, q.ErrInvalidQoS) {
		t.Fatalf("invalid QoS err = %v", err)
	}
	if _, err := client.Handle(q.Packet{Type: q.CONNECT}); !errors.Is(err, q.ErrUnsupportedPacket) {
		t.Fatalf("unsupported packet err = %v", err)
	}
	if err := client.SetLocalReceiveMaximum(0); !errors.Is(err, q.ErrInvalidReceiveMaximum) {
		t.Fatalf("zero local Receive Maximum err = %v", err)
	}
	if _, err := client.SetPeerReceiveMaximum(0); !errors.Is(err, q.ErrInvalidReceiveMaximum) {
		t.Fatalf("zero peer Receive Maximum err = %v", err)
	}
	if err := client.SetLocalReceiveMaximum(7); err != nil {
		t.Fatal(err)
	}
	if client.LocalReceiveMaximum() != 7 {
		t.Fatalf("local Receive Maximum = %d, want 7", client.LocalReceiveMaximum())
	}
}

func TestCloneIsIndependent(t *testing.T) {
	client := q.NewSession(q.Config{PeerReceiveMaximum: 3})
	mustPublish(t, client, testMessage("a", q.QoS2))
	clone := client.Clone()
	if clone.InFlightCount() != 1 {
		t.Fatalf("clone in flight = %d, want 1", clone.InFlightCount())
	}

	clone.Disconnect()
	if _, err := clone.Connect(true, 3); err != nil {
		t.Fatal(err)
	}
	if clone.InFlightCount() != 0 {
		t.Fatalf("clone clean start kept %d", clone.InFlightCount())
	}
	if client.InFlightCount() != 1 {
		t.Fatalf("clone mutation affected source: %d", client.InFlightCount())
	}
}
