package quic

import (
	"testing"
	"time"
)

type fakeClock struct {
	now time.Time
}

func newFakeClock() *fakeClock {
	return &fakeClock{now: time.Date(2026, time.February, 3, 4, 5, 6, 0, time.UTC)}
}

func (c *fakeClock) Now() time.Time { return c.now }

func (c *fakeClock) Advance(d time.Duration) { c.now = c.now.Add(d) }

func testConfig() Config {
	return Config{
		InitialRTT:  100 * time.Millisecond,
		MaxAckDelay: 25 * time.Millisecond,
	}
}

func newTestRecovery(t *testing.T, cfg Config) (*Recovery, *fakeClock) {
	t.Helper()
	r, err := New(cfg)
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	return r, newFakeClock()
}

func sendPacket(t *testing.T, r *Recovery, c *fakeClock, p SentPacket) {
	t.Helper()
	p.TimeSent = c.Now()
	if err := r.OnPacketSent(c.Now(), p); err != nil {
		t.Fatalf("OnPacketSent(%+v): %v", p, err)
	}
}

func send(t *testing.T, r *Recovery, c *fakeClock, space SpaceID, pn PacketNumber, size int, ackEliciting bool, ecn ECNCodepoint) {
	t.Helper()
	sendPacket(t, r, c, SentPacket{
		Space:        space,
		PacketNumber: pn,
		Size:         size,
		AckEliciting: ackEliciting,
		ECN:          ecn,
	})
}

func receiveAck(t *testing.T, r *Recovery, c *fakeClock, space SpaceID, frame AckFrame) AckOutcome {
	t.Helper()
	out, err := r.OnAckReceived(c.Now(), space, frame)
	if err != nil {
		t.Fatalf("OnAckReceived: %v", err)
	}
	return out
}

func ackUpTo(t *testing.T, r *Recovery, c *fakeClock, space SpaceID, largest PacketNumber) AckOutcome {
	t.Helper()
	return receiveAck(t, r, c, space, AckFrame{Ranges: []PacketNumberRange{{Smallest: 0, Largest: largest}}})
}

func ackOne(t *testing.T, r *Recovery, c *fakeClock, space SpaceID, pn PacketNumber) AckOutcome {
	t.Helper()
	return receiveAck(t, r, c, space, AckFrame{Ranges: []PacketNumberRange{{Smallest: pn, Largest: pn}}})
}

func wantDuration(t *testing.T, name string, got, want time.Duration) {
	t.Helper()
	if got != want {
		t.Errorf("%s = %v, want %v", name, got, want)
	}
}

func wantLost(t *testing.T, lost []PacketLost, want ...PacketNumber) {
	t.Helper()
	if len(lost) != len(want) {
		t.Fatalf("lost packet count = %d (%v), want %d", len(lost), lost, len(want))
	}
	for i, pn := range want {
		if lost[i].PacketNumber != pn {
			t.Errorf("lost[%d] = %d, want %d", i, lost[i].PacketNumber, pn)
		}
	}
}
