package quic

import (
	"testing"
	"time"
)

func TestPacketThresholdLoss(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())
	start := c.Now()

	for pn := PacketNumber(0); pn < 6; pn++ {
		send(t, r, c, SpaceApplication, pn, 1000, true, ECTNotECT)
	}
	if got := r.BytesInFlight(); got != 6000 {
		t.Fatalf("bytes in flight = %d, want 6000", got)
	}

	c.Advance(100 * time.Millisecond)
	out := ackOne(t, r, c, SpaceApplication, 5)
	wantLost(t, out.Lost, 0, 1, 2)
	if got := r.BytesInFlight(); got != 2000 {
		t.Errorf("bytes in flight = %d, want 2000", got)
	}
	if got := r.AckElicitingInFlight(SpaceApplication); got != 2 {
		t.Errorf("ack-eliciting in flight = %d, want 2", got)
	}

	wantDeadline := start.Add(112500 * time.Microsecond)
	lossTime, ok := r.LossTime(SpaceApplication)
	if !ok || !lossTime.Equal(wantDeadline) {
		t.Fatalf("loss_time = %v (ok=%v), want %v", lossTime, ok, wantDeadline)
	}
	timer, ok := r.NextTimer()
	if !ok || timer.Kind != TimerLoss || timer.Space != SpaceApplication || !timer.Deadline.Equal(wantDeadline) {
		t.Fatalf("next timer = %+v (ok=%v), want loss timer at %v", timer, ok, wantDeadline)
	}

	c.Advance(12500 * time.Microsecond)
	timeout, err := r.OnLossDetectionTimeout(c.Now())
	if err != nil {
		t.Fatalf("OnLossDetectionTimeout: %v", err)
	}
	if timeout.Kind != TimeoutLoss {
		t.Fatalf("timeout kind = %v, want loss", timeout.Kind)
	}
	wantLost(t, timeout.Lost, 3, 4)
	if got := r.BytesInFlight(); got != 0 {
		t.Errorf("bytes in flight = %d, want 0", got)
	}
	if _, ok := r.NextTimer(); ok {
		t.Error("no timer should be armed with no packets in flight")
	}
}

func TestTimeThresholdLossWithoutPacketThreshold(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())

	send(t, r, c, SpaceApplication, 0, 1200, true, ECTNotECT)
	c.Advance(100 * time.Millisecond)
	receiveAck(t, r, c, SpaceApplication, AckFrame{Ranges: []PacketNumberRange{{0, 0}}})

	c.Advance(100 * time.Millisecond)
	send(t, r, c, SpaceApplication, 1, 1200, true, ECTNotECT)
	c.Advance(300 * time.Millisecond)
	send(t, r, c, SpaceApplication, 2, 1200, true, ECTNotECT)
	c.Advance(100 * time.Millisecond)
	out := ackOne(t, r, c, SpaceApplication, 2)

	// Only one packet number separates 1 from 2, so the packet threshold
	// cannot apply; the packet is old enough for the time threshold.
	wantLost(t, out.Lost, 1)
	if out.Lost[0].AckEliciting != true {
		t.Error("lost packet should retain its ack-eliciting flag")
	}
	if got := r.BytesInFlight(); got != 0 {
		t.Errorf("bytes in flight = %d, want 0", got)
	}
}

func TestLossTimeSuspectedPacket(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())
	start := c.Now()

	send(t, r, c, SpaceApplication, 0, 1200, true, ECTNotECT)
	c.Advance(100 * time.Millisecond)
	receiveAck(t, r, c, SpaceApplication, AckFrame{Ranges: []PacketNumberRange{{0, 0}}})

	// loss_delay is 112.5ms. Packet 1 is sent 110ms before the ACK, so it is
	// suspected but not yet lost; its exact loss_time must be recorded.
	c.Advance(470 * time.Millisecond)
	send(t, r, c, SpaceApplication, 1, 1200, true, ECTNotECT)
	c.Advance(10 * time.Millisecond)
	send(t, r, c, SpaceApplication, 2, 1200, true, ECTNotECT)
	c.Advance(100 * time.Millisecond)
	out := ackOne(t, r, c, SpaceApplication, 2)
	if len(out.Lost) != 0 {
		t.Fatalf("no packet should be lost yet, got %v", out.Lost)
	}

	wantDeadline := start.Add(682500 * time.Microsecond)
	lossTime, ok := r.LossTime(SpaceApplication)
	if !ok || !lossTime.Equal(wantDeadline) {
		t.Fatalf("loss_time = %v (ok=%v), want %v", lossTime, ok, wantDeadline)
	}
	timer, ok := r.NextTimer()
	if !ok || timer.Kind != TimerLoss || !timer.Deadline.Equal(wantDeadline) {
		t.Fatalf("next timer = %+v (ok=%v), want loss timer at %v", timer, ok, wantDeadline)
	}

	c.Advance(2500 * time.Microsecond)
	timeout, err := r.OnLossDetectionTimeout(c.Now())
	if err != nil {
		t.Fatalf("OnLossDetectionTimeout: %v", err)
	}
	wantLost(t, timeout.Lost, 1)
}

func TestThreeSpacesAreIndependent(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())

	spaces := []SpaceID{SpaceInitial, SpaceHandshake, SpaceApplication}
	for _, space := range spaces {
		for pn := PacketNumber(0); pn < 5; pn++ {
			send(t, r, c, space, pn, 1000, true, ECTNotECT)
		}
	}
	if got := r.BytesInFlight(); got != 15*1000 {
		t.Fatalf("bytes in flight = %d, want 15000", got)
	}

	c.Advance(100 * time.Millisecond)
	out := ackOne(t, r, c, SpaceHandshake, 4)
	if len(out.Lost) != 2 || out.Lost[0].Space != SpaceHandshake || out.Lost[1].Space != SpaceHandshake {
		t.Fatalf("lost = %v, want two Handshake losses", out.Lost)
	}
	wantLost(t, out.Lost, 0, 1)

	for _, space := range []SpaceID{SpaceInitial, SpaceApplication} {
		if _, ok := r.LargestAcked(space); ok {
			t.Errorf("%s largest_acked set by an ACK in another space", space)
		}
		if got := r.AckElicitingInFlight(space); got != 5 {
			t.Errorf("%s ack-eliciting in flight = %d, want 5", space, got)
		}
	}
	if got := r.BytesInFlightInSpace(SpaceHandshake); got != 2000 {
		t.Errorf("Handshake bytes in flight = %d, want 2000", got)
	}
	if got := r.BytesInFlight(); got != 12000 {
		t.Errorf("total bytes in flight = %d, want 12000", got)
	}

	out = ackOne(t, r, c, SpaceInitial, 4)
	wantLost(t, out.Lost, 0, 1)
	if got := r.BytesInFlightInSpace(SpaceHandshake); got != 2000 {
		t.Errorf("Handshake bytes changed after Initial ACK: %d", got)
	}
	if got := r.BytesInFlightInSpace(SpaceApplication); got != 5000 {
		t.Errorf("Application bytes changed after Initial ACK: %d", got)
	}
	if got := r.BytesInFlight(); got != 9000 {
		t.Errorf("total bytes in flight = %d, want 9000", got)
	}
}

func TestLossDetectionAcrossSpacesPicksEarliestLossTime(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())
	start := c.Now()

	for pn := PacketNumber(0); pn < 5; pn++ {
		send(t, r, c, SpaceInitial, pn, 1200, true, ECTNotECT)
	}
	c.Advance(50 * time.Millisecond)
	for pn := PacketNumber(0); pn < 5; pn++ {
		send(t, r, c, SpaceHandshake, pn, 1200, true, ECTNotECT)
	}

	// Initial samples 100ms, Handshake samples 150ms, so Initial has the
	// shorter loss delay (112.5ms vs 168.75ms).
	c.Advance(50 * time.Millisecond)
	receiveAck(t, r, c, SpaceInitial, AckFrame{Ranges: []PacketNumberRange{{4, 4}}})
	c.Advance(100 * time.Millisecond)
	receiveAck(t, r, c, SpaceHandshake, AckFrame{Ranges: []PacketNumberRange{{4, 4}}})

	initialLoss, ok := r.LossTime(SpaceInitial)
	if !ok {
		t.Fatal("Initial loss time not set")
	}
	handshakeLoss, ok := r.LossTime(SpaceHandshake)
	if !ok {
		t.Fatal("Handshake loss time not set")
	}
	if !initialLoss.Before(handshakeLoss) {
		t.Fatalf("Initial loss time %v should precede Handshake %v", initialLoss, handshakeLoss)
	}
	if !initialLoss.Equal(start.Add(112500 * time.Microsecond)) {
		t.Errorf("Initial loss time = %v, want %v", initialLoss, start.Add(112500*time.Microsecond))
	}
	if want := start.Add(50*time.Millisecond + 168750*time.Microsecond); !handshakeLoss.Equal(want) {
		t.Errorf("Handshake loss time = %v, want %v", handshakeLoss, want)
	}

	timer, ok := r.NextTimer()
	if !ok || timer.Kind != TimerLoss || timer.Space != SpaceInitial {
		t.Fatalf("next timer = %+v (ok=%v), want Initial loss timer", timer, ok)
	}
}
