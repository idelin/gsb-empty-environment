package quic

import (
	"testing"

	"prescreen.local/ps-b942e73690/clock"
)

func TestNoAlarmWithoutOutstanding(t *testing.T) {
	_, h, _ := newTestHandler()
	if _, _, armed := h.Alarm(); armed {
		t.Fatal("timer must be disarmed with nothing in flight")
	}
	if h.AlarmDue() {
		t.Fatal("nothing can be due when disarmed")
	}
	if sp, bo, err := h.OnTimeout(); err != nil || sp != 0 || bo != 0 {
		t.Fatalf("timeout while disarmed: sp=%v bo=%d err=%v", sp, bo, err)
	}
}

func TestStaleACKIsIgnored(t *testing.T) {
	_, h, cc := newTestHandler()
	sendPkt(h, SpaceAppData, 1, h.clock.Now())
	sendPkt(h, SpaceAppData, 2, h.clock.Now())
	f := &AckFrame{LargestAcked: 2, Ranges: []AckRange{{Smallest: 1, Largest: 2}}}
	if _, _, err := h.ReceiveAck(SpaceAppData, f); err != nil {
		t.Fatal(err)
	}
	acked := cc.acked
	// Replay the same frame: it must be a complete no-op.
	if n, _, err := h.ReceiveAck(SpaceAppData, f); err != nil || n != 0 {
		t.Fatalf("stale ACK: n=%d err=%v", n, err)
	}
	if cc.acked != acked {
		t.Fatal("stale ACK changed controller state")
	}
	// Unknown space is rejected.
	if _, _, err := h.ReceiveAck(Space(99), f); err != ErrUnknownSpace {
		t.Fatalf("want ErrUnknownSpace, got %v", err)
	}
	if err := h.Sent(Space(99), &SentPacket{PacketNumber: 1}); err != ErrUnknownSpace {
		t.Fatalf("sent unknown space: %v", err)
	}
}

func TestNonInFlightPacketsDoNotCount(t *testing.T) {
	_, h, cc := newTestHandler()
	// A pure ACK packet: not ack-eliciting and not in flight.
	if err := h.Sent(SpaceAppData, &SentPacket{
		PacketNumber: 1, Size: 100, SendTime: h.clock.Now(),
	}); err != nil {
		t.Fatal(err)
	}
	if h.BytesInFlight() != 0 || cc.sent != 0 {
		t.Fatal("non-in-flight packet counted")
	}
	if _, _, armed := h.Alarm(); armed {
		t.Fatal("non-ack-eliciting packet must not arm PTO")
	}
}

func TestInitialHandshakePTODoubling(t *testing.T) {
	clk, h, _ := newTestHandler()
	// Handshake unconfirmed: Initial-space PTO is doubled.
	sendPkt(h, SpaceInitial, 1, clk.now())
	_, deadline, _ := h.Alarm()
	rtt := h.RTT()
	want := 2 * (rtt.SmoothedRTT() + maxDur(4*rtt.RTTvar(), clock.Milliseconds(1)))
	if clock.Duration(deadline) != want {
		t.Fatalf("initial PTO = %d, want %d", clock.Duration(deadline), want)
	}
}

func maxDur(a, b clock.Duration) clock.Duration {
	if a > b {
		return a
	}
	return b
}
