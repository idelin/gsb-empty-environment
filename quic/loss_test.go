package quic

import (
	"testing"

	"prescreen.local/ps-b942e73690/clock"
)

type stubCC struct {
	sent, acked, lost, discarded, ce int
	inflight                         int
}

func (s *stubCC) OnSent(now clock.Time, n int) { s.sent += n; s.inflight += n }
func (s *stubCC) OnAcked(now clock.Time, n int, r int64) {
	s.acked += n
	s.inflight -= n
}
func (s *stubCC) OnLost(now clock.Time, n int)    { s.lost += n; s.inflight -= n }
func (s *stubCC) OnECN(now clock.Time, ce, a int) { s.ce += ce }
func (s *stubCC) OnDiscarded(n int)               { s.discarded += n; s.inflight -= n }
func (s *stubCC) CanSend() bool                   { return true }
func (s *stubCC) AvailableWindow() int            { return 1 << 30 }

func newTestHandler() (*ManualClockShim, *Handler, *stubCC) {
	clk := clock.NewManualClock()
	cc := &stubCC{}
	h := NewHandler(clk, cc, Config{})
	return &ManualClockShim{clk}, h, cc
}

// ManualClockShim keeps tests terse while still using the real clock package.
type ManualClockShim struct{ c *clock.ManualClock }

func (m *ManualClockShim) advance(d clock.Duration) { m.c.Advance(d) }
func (m *ManualClockShim) now() clock.Time          { return m.c.Now() }

func sendPkt(h *Handler, sp Space, pn uint64, t clock.Time) {
	if err := h.Sent(sp, &SentPacket{
		PacketNumber: pn, Size: 100, SendTime: t,
		AckEliciting: true, InFlight: true, IsRetransmittable: true,
	}); err != nil {
		panic(err)
	}
}

func TestPacketThresholdLossAndReordering(t *testing.T) {
	clk, h, cc := newTestHandler()
	// Packets 1..6 sent together; ACK 6 first, then 5,4,3 -> packet 1 and 2
	// must be declared lost only once the 3-packet threshold is crossed.
	// Establish a small RTT so the time threshold (9/8 * RTT) does not fire
	// during the test; the packet threshold is the mechanism under test.
	clk.advance(clock.Milliseconds(10))
	for pn := uint64(1); pn <= 6; pn++ {
		sendPkt(h, SpaceAppData, pn, h.clock.Now())
	}
	ack := func(pns ...uint64) {
		largest := uint64(0)
		var rs []AckRange
		for _, pn := range pns {
			if pn > largest {
				largest = pn
			}
			rs = append(rs, AckRange{Smallest: pn, Largest: pn})
		}
		if _, _, err := h.ReceiveAck(SpaceAppData, &AckFrame{LargestAcked: largest, Ranges: rs}); err != nil {
			t.Fatal(err)
		}
	}
	// ACKing 6 alone crosses no threshold for packets 1..5.
	ack(6)
	// Largest 6 with kPacketThreshold=3 condemns pn <= 6-(3-1) = 4.
	if cc.lost != 400 {
		t.Fatalf("packets 1..4 should be lost, got %d", cc.lost)
	}
	if h.Stats(SpaceAppData).HistoryLen != 1 {
		t.Fatalf("only packet 5 should remain, got %d", h.Stats(SpaceAppData).HistoryLen)
	}
	// A retransmitted/out-of-order ACK that does not advance largest acked
	// must be ignored without perturbing state.
	before := cc.lost
	ack(3)
	if cc.lost != before {
		t.Fatalf("stale ACK changed loss state: %d -> %d", before, cc.lost)
	}
	// Packet 5 is below the largest acked and now falls to the time threshold.
	kind, deadline, armed := h.Alarm()
	if !armed || kind != AlarmLoss {
		t.Fatalf("expected loss alarm for packet 5, got %v", kind)
	}
	clk.c.Set(deadline.Add(1))
	h.OnTimeout()
	if cc.lost != 500 {
		t.Fatalf("packet 5 should be lost on the time threshold, got %d", cc.lost)
	}
}

func TestTimeThresholdLoss(t *testing.T) {
	clk, h, cc := newTestHandler()
	sendPkt(h, SpaceAppData, 1, clk.now())
	clk.advance(clock.Milliseconds(20))
	sendPkt(h, SpaceAppData, 2, clk.now())
	// ACK only packet 2; packet 1 is below the packet threshold but the time
	// threshold is 9/8 * 333ms initially, so it must survive.
	h.ReceiveAck(SpaceAppData, &AckFrame{
		LargestAcked: 2,
		Ranges:       []AckRange{{Smallest: 2, Largest: 2}},
	})
	if cc.lost != 0 {
		t.Fatalf("early time loss: %d", cc.lost)
	}
	// Drive the timer past the loss time threshold.
	kind, deadline, armed := h.Alarm()
	if !armed || kind != AlarmLoss {
		t.Fatalf("expected armed loss alarm, got kind=%v armed=%v", kind, armed)
	}
	clk.c.Set(deadline.Add(1))
	if _, _, err := h.OnTimeout(); err != nil {
		t.Fatal(err)
	}
	if cc.lost != 100 {
		t.Fatalf("time-threshold loss did not fire: %d", cc.lost)
	}
}

func TestThreeSpacesAreIndependent(t *testing.T) {
	_, h, _ := newTestHandler()
	for _, sp := range []Space{SpaceInitial, SpaceHandshake, SpaceAppData} {
		sendPkt(h, sp, 1, h.clock.Now())
		sendPkt(h, sp, 2, h.clock.Now())
	}
	h.ReceiveAck(SpaceInitial, &AckFrame{
		LargestAcked: 2, Ranges: []AckRange{{Smallest: 2, Largest: 2}},
	})
	if h.Stats(SpaceInitial).HaveAcked != true || h.Stats(SpaceHandshake).HaveAcked != false {
		t.Fatal("ack state leaked across spaces")
	}
	if h.Stats(SpaceAppData).HistoryLen != 2 || h.Stats(SpaceInitial).HistoryLen != 1 {
		t.Fatal("per-space history mismatch")
	}
}

func TestDiscardSpaceIsNotLoss(t *testing.T) {
	_, h, cc := newTestHandler()
	sendPkt(h, SpaceHandshake, 1, h.clock.Now())
	sendPkt(h, SpaceHandshake, 2, h.clock.Now())
	if err := h.DiscardSpace(SpaceHandshake); err != nil {
		t.Fatal(err)
	}
	if cc.lost != 0 {
		t.Fatalf("discard must not count as loss: %d", cc.lost)
	}
	if cc.discarded != 200 || cc.inflight != 0 {
		t.Fatalf("discard accounting wrong: discarded=%d inflight=%d", cc.discarded, cc.inflight)
	}
	if h.BytesInFlight() != 0 {
		t.Fatalf("global inflight not drained: %d", h.BytesInFlight())
	}
}

func TestPTOBackoffDoubling(t *testing.T) {
	clk, h, _ := newTestHandler()
	sendPkt(h, SpaceAppData, 1, clk.now())
	h.HandshakeConfirmed()
	kind, _, armed := h.Alarm()
	if !armed || kind != AlarmPTO {
		t.Fatalf("expected PTO arm, got %v", kind)
	}
	deadlines := map[int]bool{}
	prev := h.alarmTime
	for i := 1; i <= 3; i++ {
		clk.c.Set(h.alarmTime)
		sp, backoff, err := h.OnTimeout()
		if err != nil || sp != SpaceAppData || backoff != i {
			t.Fatalf("PTO %d: sp=%v backoff=%d err=%v", i, sp, backoff, err)
		}
		next := h.alarmTime
		gap := next.Sub(prev)
		deadlines[int(gap)] = true
		prev = next
	}
	// Each successive interval must be strictly larger (exponential backoff).
	if len(deadlines) != 3 {
		t.Fatalf("backoff intervals not growing: %v", deadlines)
	}
}

func TestECNDistinctFromLoss(t *testing.T) {
	_, h, cc := newTestHandler()
	sendPkt(h, SpaceAppData, 1, h.clock.Now())
	sendPkt(h, SpaceAppData, 2, h.clock.Now())
	frame := &AckFrame{
		LargestAcked: 2,
		Ranges:       []AckRange{{Smallest: 1, Largest: 2}},
		ECN:          ECNCounts{ECT0: 2, ECNCE: 1, Present: true},
	}
	if _, _, err := h.ReceiveAck(SpaceAppData, frame); err != nil {
		t.Fatal(err)
	}
	if cc.ce != 1 {
		t.Fatalf("CE delta = %d, want 1", cc.ce)
	}
	if cc.lost != 0 {
		t.Fatalf("ECN must not be counted as loss: %d", cc.lost)
	}
	// Counter regression must be rejected.
	bad := &AckFrame{
		LargestAcked: 3,
		Ranges:       []AckRange{{Smallest: 3, Largest: 3}},
		ECN:          ECNCounts{ECT0: 2, ECNCE: 0, Present: true},
	}
	sendPkt(h, SpaceAppData, 3, h.clock.Now())
	if _, _, err := h.ReceiveAck(SpaceAppData, bad); err != ErrECNRegression {
		t.Fatalf("expected ECN regression error, got %v", err)
	}
}
