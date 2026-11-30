package qos2_test

import (
	"testing"

	q "prescreen.local/ps-ab5ed0ceb6"
)

func testMessage(name string, qos q.QoS) q.Message {
	return q.Message{
		Topic:   "iot/" + name,
		Payload: []byte(name),
		QoS:     qos,
	}
}

func mustPublish(t *testing.T, s *q.Session, msg q.Message) q.Result {
	t.Helper()
	res, err := s.Publish(msg)
	if err != nil {
		t.Fatalf("Publish(%s): %v", msg.Topic, err)
	}
	return res
}

func mustHandle(t *testing.T, s *q.Session, p q.Packet) q.Result {
	t.Helper()
	res, err := s.Handle(p)
	if err != nil {
		t.Fatalf("Handle(%s id=%d reason=0x%02x): %v", p.Type, p.PacketID, byte(p.ReasonCode), err)
	}
	return res
}

func packetsOfType(packets []q.Packet, typ q.PacketType) []q.Packet {
	var out []q.Packet
	for _, p := range packets {
		if p.Type == typ {
			out = append(out, p)
		}
	}
	return out
}

func singlePacket(t *testing.T, packets []q.Packet, typ q.PacketType) q.Packet {
	t.Helper()
	found := packetsOfType(packets, typ)
	if len(found) != 1 {
		t.Fatalf("want exactly one %s, got %d in %+v", typ, len(found), packets)
	}
	return found[0]
}

func assertWindow(t *testing.T, s *q.Session, limit uint16) {
	t.Helper()
	if got := s.InFlightCount(); got > int(limit) {
		t.Fatalf("window overrun: %d in flight > Receive Maximum %d", got, limit)
	}
	if got := s.PendingCount(); got > int(limit) {
		t.Fatalf("inbound window overrun: %d latched > Receive Maximum %d", got, limit)
	}
}

func assertPayloads(t *testing.T, got []q.Message, want ...string) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("delivered %d messages, want %d (%+v)", len(got), len(want), got)
	}
	for i := range want {
		if string(got[i].Payload) != want[i] {
			t.Fatalf("delivery %d payload = %q, want %q", i, got[i].Payload, want[i])
		}
	}
}
