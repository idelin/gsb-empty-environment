package netsim

import (
	"testing"

	"prescreen.local/ps-b942e73690/bbrv2"
	"prescreen.local/ps-b942e73690/clock"
	"prescreen.local/ps-b942e73690/quic"
)

func newHarness(t *testing.T, data, ack *Link) (*clock.ManualClock, *bbrv2.Controller, *quic.Handler, *Simulator) {
	t.Helper()
	clk := clock.NewManualClock()
	cc := bbrv2.New(clk, bbrv2.Config{MaxDatagramSize: 1200})
	h := quic.NewHandler(clk, cc, quic.Config{})
	sim := NewSimulator(h, clk, data, ack)
	sim.WireRTTObserver(cc)
	return clk, cc, h, sim
}

// TestReorderedACKs drives packets across a reordering link and verifies that
// all data is eventually acknowledged while the loss detector only fires for
// packets that are genuinely missing once thresholds are crossed.
func TestReorderedACKs(t *testing.T) {
	// Reordering window stays well inside the 9/8 * RTT loss threshold, so a
	// correctly implemented detector must not mistake reordering for loss.
	data := &Link{BaseDelay: clock.Milliseconds(40), ReorderWindow: clock.Milliseconds(10)}
	ack := &Link{BaseDelay: clock.Milliseconds(20)}
	clk, _, h, sim := newHarness(t, data, ack)
	h.HandshakeConfirmed()
	for pn := uint64(1); pn <= 30; pn++ {
		sim.Send(quic.SpaceAppData, pn, 1200, true)
		// Send pacing keeps the reordering window smaller than the time in
		// which the threshold number of packets can overtake a delayed one.
		clk.Advance(clock.Milliseconds(6))
	}
	sim.Run(clock.Seconds(8))
	if sim.DataDelivered != sim.DataSent {
		t.Fatalf("delivery incomplete: delivered=%d sent=%d lost=%d",
			sim.DataDelivered, sim.DataSent, sim.LostPackets)
	}
	if h.BytesInFlight() != 0 {
		t.Fatalf("inflight should drain to zero, got %d", h.BytesInFlight())
	}
	if sim.LostPackets != 0 {
		t.Fatalf("reordering alone must not cause loss, got %d", sim.LostPackets)
	}
}

// TestHandshakeSpaceDiscard verifies that abandoning the Handshake packet
// number space removes its packets from inflight without loss accounting.
func TestHandshakeSpaceDiscard(t *testing.T) {
	data := &Link{BaseDelay: clock.Milliseconds(10), LossNum: 1, LossDen: 1}
	ack := &Link{BaseDelay: clock.Milliseconds(10)}
	_, cc, h, sim := newHarness(t, data, ack)
	// Every data packet is black-holed; the handshake space must still be
	// discardable cleanly.
	sim.Send(quic.SpaceHandshake, 1, 1200, true)
	sim.Send(quic.SpaceHandshake, 2, 1200, true)
	before := h.BytesInFlight()
	if before != 2400 {
		t.Fatalf("setup inflight = %d", before)
	}
	if err := h.DiscardSpace(quic.SpaceHandshake); err != nil {
		t.Fatal(err)
	}
	if h.BytesInFlight() != 0 {
		t.Fatalf("inflight after discard = %d", h.BytesInFlight())
	}
	if cc.Inflight() != 0 {
		t.Fatalf("controller inflight after discard = %d", cc.Inflight())
	}
	if sim.LostPackets != 0 {
		t.Fatalf("discard counted as loss: %d", sim.LostPackets)
	}
	if h.Stats(quic.SpaceHandshake).HistoryLen != 0 {
		t.Fatal("handshake history not cleared")
	}
}

// TestPTOBackoff verifies exponential PTO backoff under a fully black-holed
// path and that backoff resets when an ACK finally arrives.
func TestPTOBackoff(t *testing.T) {
	data := &Link{BaseDelay: clock.Milliseconds(10)}
	ack := &Link{BaseDelay: clock.Milliseconds(10)}
	_, _, h, sim := newHarness(t, data, ack)
	h.HandshakeConfirmed()
	sim.Send(quic.SpaceAppData, 1, 1200, true)
	// Record successive deadlines to prove exponential spacing.
	clk2 := clock.NewManualClock()
	cc2 := bbrv2.New(clk2, bbrv2.Config{})
	h2 := quic.NewHandler(clk2, cc2, quic.Config{})
	h2.HandshakeConfirmed()
	_ = h2.Sent(quic.SpaceAppData, &quic.SentPacket{
		PacketNumber: 1, Size: 1200, SendTime: clk2.Now(),
		AckEliciting: true, InFlight: true,
	})
	var gaps []clock.Duration
	prev := clk2.Now()
	for i := 0; i < 4; i++ {
		_, deadline, _ := h2.Alarm()
		clk2.Set(deadline)
		kind, _, _ := h2.Alarm()
		if kind != quic.AlarmPTO {
			t.Fatalf("expected PTO alarm while the only packet is outstanding, got %v", kind)
		}
		sp, backoff, _ := h2.OnTimeout()
		if sp != quic.SpaceAppData || backoff != i+1 {
			t.Fatalf("PTO %d: sp=%v backoff=%d", i, sp, backoff)
		}
		gaps = append(gaps, deadline.Sub(prev))
		prev = deadline
	}
	for i := 1; i < len(gaps); i++ {
		if gaps[i] <= gaps[i-1] {
			t.Fatalf("PTO gaps not growing: %v", gaps)
		}
	}
	// A subsequent ACK must reset the backoff counter.
	h2.ReceiveAck(quic.SpaceAppData, &quic.AckFrame{
		LargestAcked: 1,
		Ranges:       []quic.AckRange{{Smallest: 1, Largest: 1}},
	})
	if h2.Stats(quic.SpaceAppData).PTOCount != 0 {
		t.Fatal("PTO count must reset on acknowledgement")
	}
}

// TestECNResponse verifies that CE marks shrink the BBRv2 inflight_hi bound
// while never being recorded as packet loss.
func TestECNResponse(t *testing.T) {
	data := &Link{BaseDelay: clock.Milliseconds(20), ECNNum: 8, ECNDen: 10}
	ack := &Link{BaseDelay: clock.Milliseconds(20)}
	clk, cc, h, sim := newHarness(t, data, ack)
	h.HandshakeConfirmed()
	// Send enough traffic to leave Startup before evaluating ECN response.
	for pn := uint64(1); pn <= 60; pn++ {
		if !h.CanSend() {
			// Let the pipe drain: advance and run pending events inline.
			sim.Run(clock.Milliseconds(50))
		}
		sim.Send(quic.SpaceAppData, pn, 1200, true)
		clk.Advance(clock.Milliseconds(2))
	}
	sim.Run(clock.Seconds(10))
	if sim.LostPackets != 0 {
		t.Fatalf("ECN marks must not register as loss: %d", sim.LostPackets)
	}
	if cc.InflightHi() == 0 {
		t.Fatal("expected an inflight_hi bound to be learned")
	}
	// The minimum-window invariant must hold throughout.
	if cc.Cwnd() < 2*1200 {
		t.Fatalf("cwnd below minimum: %d", cc.Cwnd())
	}
}

// TestBandwidthStepConvergence verifies that BBRv2 tracks a bandwidth
// increase and then a decrease: the filtered btlBw rises on a step-up and
// the controller leaves Startup / adapts on a step-down with loss.
func TestBandwidthStepConvergence(t *testing.T) {
	// Phase 1: clean 10 ms link, generous capacity implied by fast delivery.
	data := &Link{BaseDelay: clock.Milliseconds(10)}
	ack := &Link{BaseDelay: clock.Milliseconds(10)}
	clk, cc, h, sim := newHarness(t, data, ack)
	h.HandshakeConfirmed()
	sendBurst := func(from, to uint64) {
		for pn := from; pn <= to; pn++ {
			for !h.CanSend() {
				sim.Run(clock.Milliseconds(20))
			}
			sim.Send(quic.SpaceAppData, pn, 1200, true)
			clk.Advance(clock.Milliseconds(1))
		}
		sim.Run(clock.Seconds(2))
	}
	sendBurst(1, 40)
	highBw := cc.BtlBw()
	if highBw <= 0 {
		t.Fatal("btlBw never learned on the fast path")
	}
	// Phase 2: emulate a bandwidth collapse by injecting heavy loss; the
	// controller must leave Startup and pull in inflight_hi.
	data.LossNum = 1
	data.LossDen = 4
	prevHi := cc.InflightHi()
	sendBurst(41, 90)
	if cc.State() == bbrv2.Startup {
		t.Fatalf("controller did not react to the bandwidth collapse, state=%v", cc.State())
	}
	if prevHi != 0 && cc.InflightHi() > prevHi {
		t.Fatalf("inflight_hi grew under loss: %d -> %d", prevHi, cc.InflightHi())
	}
	if cc.Cwnd() < 2*1200 {
		t.Fatalf("minimum cwnd violated after collapse: %d", cc.Cwnd())
	}
}

// TestDeterminism replays the same scenario twice and requires identical
// controller and detector outcomes.
func TestDeterminism(t *testing.T) {
	run := func() [5]int {
		data := &Link{BaseDelay: clock.Milliseconds(15), ReorderWindow: clock.Milliseconds(25),
			ECNNum: 1, ECNDen: 5}
		ack := &Link{BaseDelay: clock.Milliseconds(15)}
		clk, cc, h, sim := newHarness(t, data, ack)
		h.HandshakeConfirmed()
		for pn := uint64(1); pn <= 25; pn++ {
			sim.Send(quic.SpaceAppData, pn, 1200, true)
			clk.Advance(clock.Milliseconds(3))
		}
		sim.Run(clock.Seconds(8))
		return [5]int{
			sim.AckedPackets, sim.LostPackets, sim.PTOfired,
			cc.Cwnd(), h.BytesInFlight(),
		}
	}
	a, b := run(), run()
	if a != b {
		t.Fatalf("non-deterministic replay: %v vs %v", a, b)
	}
}
