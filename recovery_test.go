package quic

import (
	"errors"
	"testing"
	"time"
)

func TestPTOBackoffAndProbe(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())
	start := c.Now()

	send(t, r, c, SpaceInitial, 0, 1200, true, ECTNotECT)
	timer, ok := r.NextTimer()
	if !ok || timer.Kind != TimerPTO || timer.Space != SpaceInitial {
		t.Fatalf("next timer = %+v, want Initial PTO", timer)
	}
	if want := start.Add(300 * time.Millisecond); !timer.Deadline.Equal(want) {
		t.Fatalf("PTO deadline = %v, want %v", timer.Deadline, want)
	}

	c.Advance(300 * time.Millisecond)
	out, err := r.OnLossDetectionTimeout(c.Now())
	if err != nil {
		t.Fatalf("OnLossDetectionTimeout: %v", err)
	}
	if out.Kind != TimeoutPTO || out.Space != SpaceInitial {
		t.Fatalf("timeout = %+v, want PTO in Initial", out)
	}
	if out.ProbePackets != 2 || out.PTOCount != 1 {
		t.Errorf("probe packets = %d, count = %d; want 2, 1", out.ProbePackets, out.PTOCount)
	}
	wantDuration(t, "first backed-off PTO", out.PTOPeriod, 600*time.Millisecond)

	timer, ok = r.NextTimer()
	if !ok || !timer.Deadline.Equal(start.Add(600*time.Millisecond)) {
		t.Fatalf("second timer = %+v (ok=%v), want %v", timer, ok, start.Add(600*time.Millisecond))
	}

	c.Advance(300 * time.Millisecond)
	out, err = r.OnLossDetectionTimeout(c.Now())
	if err != nil {
		t.Fatalf("OnLossDetectionTimeout: %v", err)
	}
	if out.PTOCount != 2 {
		t.Errorf("pto count = %d, want 2", out.PTOCount)
	}
	wantDuration(t, "second backed-off PTO", out.PTOPeriod, 1200*time.Millisecond)
	timer, ok = r.NextTimer()
	if !ok || !timer.Deadline.Equal(start.Add(1200*time.Millisecond)) {
		t.Fatalf("third timer = %+v (ok=%v), want %v", timer, ok, start.Add(1200*time.Millisecond))
	}
}

func TestPTOBackoffResetByAck(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())

	send(t, r, c, SpaceInitial, 0, 1200, true, ECTNotECT)
	c.Advance(300 * time.Millisecond)
	if _, err := r.OnLossDetectionTimeout(c.Now()); err != nil {
		t.Fatalf("OnLossDetectionTimeout: %v", err)
	}
	if got := r.PTOCount(); got != 1 {
		t.Fatalf("pto count = %d, want 1", got)
	}

	send(t, r, c, SpaceInitial, 1, 1200, true, ECTNotECT)
	c.Advance(50 * time.Millisecond)
	receiveAck(t, r, c, SpaceInitial, AckFrame{Ranges: []PacketNumberRange{{1, 1}}})
	if got := r.PTOCount(); got != 0 {
		t.Errorf("pto count after ACK = %d, want 0", got)
	}
}

func TestApplicationDataPTORequiresHandshakeConfirmation(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())
	start := c.Now()

	send(t, r, c, SpaceApplication, 0, 1200, true, ECTNotECT)
	if _, ok := r.NextTimer(); ok {
		t.Fatal("Application Data must not arm a PTO before handshake confirmation")
	}

	r.SetHandshakeConfirmed()
	timer, ok := r.NextTimer()
	if !ok || timer.Kind != TimerPTO || timer.Space != SpaceApplication {
		t.Fatalf("next timer = %+v (ok=%v), want Application PTO", timer, ok)
	}
	// PTO = smoothed + 4*rttvar + max_ack_delay = 100 + 200 + 25 = 325ms.
	if want := start.Add(325 * time.Millisecond); !timer.Deadline.Equal(want) {
		t.Errorf("PTO deadline = %v, want %v", timer.Deadline, want)
	}
}

func TestApplicationPTOBackoffDoesNotDoubleMaxAckDelay(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())
	start := c.Now()
	r.SetHandshakeConfirmed()

	send(t, r, c, SpaceApplication, 0, 1200, true, ECTNotECT)
	timer, ok := r.NextTimer()
	if !ok || !timer.Deadline.Equal(start.Add(325*time.Millisecond)) {
		t.Fatalf("initial Application PTO = %+v (ok=%v), want %v", timer, ok, start.Add(325*time.Millisecond))
	}

	c.Advance(325 * time.Millisecond)
	out, err := r.OnLossDetectionTimeout(c.Now())
	if err != nil {
		t.Fatalf("OnLossDetectionTimeout: %v", err)
	}
	// (smoothed + 4*rttvar) is doubled; max_ack_delay is added once.
	wantDuration(t, "backed-off PTO period", out.PTOPeriod, 600*time.Millisecond)
	timer, ok = r.NextTimer()
	if !ok || !timer.Deadline.Equal(start.Add(625*time.Millisecond)) {
		t.Fatalf("backed-off Application PTO = %+v (ok=%v), want %v", timer, ok, start.Add(625*time.Millisecond))
	}
}

func TestPTOSpaceSelection(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())
	start := c.Now()
	r.SetHandshakeConfirmed()

	send(t, r, c, SpaceInitial, 0, 1200, true, ECTNotECT)
	c.Advance(50 * time.Millisecond)
	send(t, r, c, SpaceApplication, 0, 1200, true, ECTNotECT)

	timer, ok := r.NextTimer()
	if !ok || timer.Space != SpaceInitial {
		t.Fatalf("next timer = %+v (ok=%v), want Initial PTO", timer, ok)
	}
	if want := start.Add(300 * time.Millisecond); !timer.Deadline.Equal(want) {
		t.Errorf("Initial PTO deadline = %v, want %v", timer.Deadline, want)
	}

	if err := r.DiscardSpace(SpaceInitial); err != nil {
		t.Fatalf("DiscardSpace: %v", err)
	}
	timer, ok = r.NextTimer()
	if !ok || timer.Space != SpaceApplication {
		t.Fatalf("next timer after discard = %+v (ok=%v), want Application PTO", timer, ok)
	}
	if want := start.Add(50*time.Millisecond + 325*time.Millisecond); !timer.Deadline.Equal(want) {
		t.Errorf("Application PTO deadline = %v, want %v", timer.Deadline, want)
	}
}

func TestServerAntiAmplificationSuppressesPTO(t *testing.T) {
	cfg := testConfig()
	cfg.IsServer = true
	r, c := newTestRecovery(t, cfg)

	r.OnBytesReceived(1000) // budget is 3000 bytes
	send(t, r, c, SpaceInitial, 0, 1500, true, ECTNotECT)
	send(t, r, c, SpaceInitial, 1, 1500, true, ECTNotECT)
	if !r.AmplificationBlocked() {
		t.Fatal("server should be amplification blocked")
	}
	if _, ok := r.NextTimer(); ok {
		t.Fatal("blocked server must not arm a PTO")
	}

	// More bytes received raises the 3x budget and the PTO can be armed.
	r.OnBytesReceived(1000)
	if r.AmplificationBlocked() {
		t.Fatal("server should no longer be amplification blocked")
	}
	timer, ok := r.NextTimer()
	if !ok || timer.Kind != TimerPTO || timer.Space != SpaceInitial {
		t.Fatalf("next timer = %+v (ok=%v), want Initial PTO", timer, ok)
	}
}

func TestAntiAmplificationLiftedByAddressValidation(t *testing.T) {
	cfg := testConfig()
	cfg.IsServer = true
	r, c := newTestRecovery(t, cfg)

	send(t, r, c, SpaceInitial, 0, 1200, true, ECTNotECT)
	if !r.AmplificationBlocked() {
		t.Fatal("server with no received bytes must be blocked")
	}
	if _, ok := r.NextTimer(); ok {
		t.Fatal("blocked server must not arm a PTO")
	}

	r.SetPeerAddressValidated()
	if r.AmplificationBlocked() {
		t.Fatal("validated address must lift the limit")
	}
	if _, ok := r.NextTimer(); !ok {
		t.Fatal("PTO should be armed after validation")
	}
}

func TestClientIgnoresAntiAmplification(t *testing.T) {
	cfg := testConfig()
	r, c := newTestRecovery(t, cfg)

	r.OnBytesReceived(1000)
	send(t, r, c, SpaceInitial, 0, 1200, true, ECTNotECT)
	send(t, r, c, SpaceInitial, 1, 1200, true, ECTNotECT)
	if r.AmplificationBlocked() {
		t.Fatal("client must not be anti-amplification blocked")
	}
	if _, ok := r.NextTimer(); !ok {
		t.Fatal("client PTO should be armed")
	}
}

func TestLossTimerStillArmedWhileAmplificationBlocked(t *testing.T) {
	cfg := testConfig()
	cfg.IsServer = true
	r, c := newTestRecovery(t, cfg)

	r.OnBytesReceived(1000)
	for pn := PacketNumber(0); pn < 6; pn++ {
		send(t, r, c, SpaceInitial, pn, 1200, true, ECTNotECT)
	}
	c.Advance(100 * time.Millisecond)
	out := ackOne(t, r, c, SpaceInitial, 5)
	wantLost(t, out.Lost, 0, 1, 2)
	if !r.AmplificationBlocked() {
		t.Fatal("expected server to be amplification blocked")
	}

	timer, ok := r.NextTimer()
	if !ok || timer.Kind != TimerLoss {
		t.Fatalf("next timer = %+v (ok=%v), want loss timer despite amplification limit", timer, ok)
	}
}

func TestDiscardSpaceReleasesBytesAndRecomputesTimer(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())
	start := c.Now()

	send(t, r, c, SpaceHandshake, 0, 1200, true, ECTNotECT)
	c.Advance(100 * time.Millisecond)
	send(t, r, c, SpaceInitial, 0, 1200, true, ECTNotECT)

	timer, ok := r.NextTimer()
	if !ok || timer.Space != SpaceHandshake {
		t.Fatalf("next timer = %+v (ok=%v), want Handshake PTO", timer, ok)
	}
	if want := start.Add(300 * time.Millisecond); !timer.Deadline.Equal(want) {
		t.Fatalf("Handshake PTO = %v, want %v", timer.Deadline, want)
	}

	if err := r.DiscardSpace(SpaceHandshake); err != nil {
		t.Fatalf("DiscardSpace: %v", err)
	}
	if got := r.BytesInFlight(); got != 1200 {
		t.Errorf("bytes in flight = %d, want 1200", got)
	}
	if got := r.PacketsInFlight(SpaceHandshake); got != 0 {
		t.Errorf("Handshake packets in flight = %d, want 0", got)
	}
	if !r.SpaceDiscarded(SpaceHandshake) {
		t.Error("Handshake space should be discarded")
	}

	timer, ok = r.NextTimer()
	if !ok || timer.Space != SpaceInitial {
		t.Fatalf("next timer after discard = %+v (ok=%v), want Initial PTO", timer, ok)
	}
	if want := start.Add(400 * time.Millisecond); !timer.Deadline.Equal(want) {
		t.Errorf("Initial PTO = %v, want %v", timer.Deadline, want)
	}

	if err := r.DiscardSpace(SpaceHandshake); err != nil {
		t.Errorf("second DiscardSpace: %v", err)
	}
	out := ackOne(t, r, c, SpaceHandshake, 0)
	if !out.Ignored {
		t.Error("ACK for discarded space should be ignored")
	}
}

func TestDiscardSpaceClearsLossTimer(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())

	for pn := PacketNumber(0); pn < 6; pn++ {
		send(t, r, c, SpaceApplication, pn, 1200, true, ECTNotECT)
	}
	c.Advance(100 * time.Millisecond)
	out := ackOne(t, r, c, SpaceApplication, 5)
	wantLost(t, out.Lost, 0, 1, 2)
	if _, ok := r.LossTime(SpaceApplication); !ok {
		t.Fatal("expected a pending loss timer")
	}

	if err := r.DiscardSpace(SpaceApplication); err != nil {
		t.Fatalf("DiscardSpace: %v", err)
	}
	if got := r.BytesInFlight(); got != 0 {
		t.Errorf("bytes in flight = %d, want 0", got)
	}
	if _, ok := r.LossTime(SpaceApplication); ok {
		t.Error("loss time should be cleared")
	}
	if _, ok := r.NextTimer(); ok {
		t.Error("no timer should be armed")
	}
}

func TestPersistentCongestionResetsWindow(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())

	// Establish an RTT sample: 100ms.
	send(t, r, c, SpaceApplication, 0, 1200, true, ECTNotECT)
	c.Advance(100 * time.Millisecond)
	receiveAck(t, r, c, SpaceApplication, AckFrame{Ranges: []PacketNumberRange{{0, 0}}})

	// Three ack-eliciting packets are lost over a span of 2.3s. The ACK at
	// 2.7s acknowledges a packet sent at 2.6s, which is outside the loss span.
	c.Advance(100 * time.Millisecond)
	send(t, r, c, SpaceApplication, 1, 1200, true, ECTNotECT)
	c.Advance(1300 * time.Millisecond)
	send(t, r, c, SpaceApplication, 2, 1200, true, ECTNotECT)
	c.Advance(1000 * time.Millisecond)
	send(t, r, c, SpaceApplication, 3, 1200, true, ECTNotECT)
	c.Advance(100 * time.Millisecond)
	send(t, r, c, SpaceApplication, 4, 1200, true, ECTNotECT)
	c.Advance(100 * time.Millisecond)

	out := ackOne(t, r, c, SpaceApplication, 4)
	wantLost(t, out.Lost, 1, 2, 3)
	if !out.PersistentCongestion {
		t.Fatalf("expected persistent congestion, outcome = %+v", out)
	}
	if !out.CongestionEvent {
		t.Error("persistent congestion must be preceded by a congestion event")
	}
	if got, want := r.CongestionWindow(), MinimumCongestionWindow(DefaultMaxDatagramSize); got != want {
		t.Errorf("congestion window = %d, want minimum %d", got, want)
	}
	if got, want := r.SlowStartThreshold(), MinimumCongestionWindow(DefaultMaxDatagramSize); got != want {
		t.Errorf("ssthresh = %d, want %d", got, want)
	}
	if got := r.PTOCount(); got != 0 {
		t.Errorf("pto count = %d, want 0 after persistent congestion", got)
	}
	if got := r.BytesInFlight(); got != 0 {
		t.Errorf("bytes in flight = %d, want 0", got)
	}
}

func TestNoPersistentCongestionWhenPacketAckedInsideSpan(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())

	send(t, r, c, SpaceApplication, 0, 1200, true, ECTNotECT)
	c.Advance(100 * time.Millisecond)
	receiveAck(t, r, c, SpaceApplication, AckFrame{Ranges: []PacketNumberRange{{0, 0}}})

	c.Advance(100 * time.Millisecond)
	send(t, r, c, SpaceApplication, 1, 1200, true, ECTNotECT)
	c.Advance(800 * time.Millisecond)
	send(t, r, c, SpaceApplication, 2, 1200, true, ECTNotECT)
	c.Advance(50 * time.Millisecond)
	receiveAck(t, r, c, SpaceApplication, AckFrame{Ranges: []PacketNumberRange{{2, 2}}})

	c.Advance(1450 * time.Millisecond)
	send(t, r, c, SpaceApplication, 3, 1200, true, ECTNotECT)
	c.Advance(100 * time.Millisecond)
	send(t, r, c, SpaceApplication, 4, 1200, true, ECTNotECT)
	c.Advance(100 * time.Millisecond)

	out := ackOne(t, r, c, SpaceApplication, 4)
	if out.PersistentCongestion {
		t.Fatalf("ACK sent inside the loss span must prevent persistent congestion: %+v", out)
	}
	if got := r.CongestionWindow(); got <= MinimumCongestionWindow(DefaultMaxDatagramSize) {
		t.Errorf("congestion window = %d, want above minimum (no persistent congestion)", got)
	}
}

func TestPersistentCongestionRequiresRTTSample(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())

	send(t, r, c, SpaceApplication, 0, 1200, true, ECTNotECT)
	c.Advance(2 * time.Second)
	send(t, r, c, SpaceApplication, 1, 1200, true, ECTNotECT)
	sendPacket(t, r, c, SentPacket{
		Space:        SpaceApplication,
		PacketNumber: 2,
		Size:         40,
		AckEliciting: false,
		InFlight:     false,
	})
	c.Advance(50 * time.Millisecond)

	// Acknowledging only an ACK-only packet does not create an RTT sample.
	ackOne(t, r, c, SpaceApplication, 2)
	if r.RTTStats().HasSample {
		t.Fatal("ACK-only packet must not create an RTT sample")
	}

	c.Advance(62500 * time.Microsecond)
	out, err := r.OnLossDetectionTimeout(c.Now())
	if err != nil {
		t.Fatalf("OnLossDetectionTimeout: %v", err)
	}
	if out.PersistentCongestion {
		t.Fatal("persistent congestion must not be declared without an RTT sample")
	}
	if got := r.CongestionWindow(); got <= MinimumCongestionWindow(DefaultMaxDatagramSize) {
		t.Errorf("congestion window = %d, want above the minimum", got)
	}
}

func TestACKOnlyAndPaddingPackets(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())
	start := c.Now()

	send(t, r, c, SpaceApplication, 0, 1200, true, ECTNotECT)
	sendPacket(t, r, c, SentPacket{
		Space:        SpaceApplication,
		PacketNumber: 1,
		Size:         40,
		AckEliciting: false,
		InFlight:     false,
	})
	if last, ok := r.TimeOfLastAckElicitingPacket(SpaceApplication); !ok || !last.Equal(start) {
		t.Errorf("time of last ack-eliciting = %v (ok=%v), want %v", last, ok, start)
	}
	if got := r.BytesInFlight(); got != 1200 {
		t.Errorf("bytes in flight = %d, want 1200 (ACK-only packet not counted)", got)
	}

	initialCwnd := r.CongestionWindow()
	c.Advance(10 * time.Millisecond)
	out := ackOne(t, r, c, SpaceApplication, 1)
	if out.RTTUpdated {
		t.Error("no RTT sample without an ack-eliciting packet")
	}
	if got := r.CongestionWindow(); got != initialCwnd {
		t.Errorf("congestion window = %d, want unchanged %d (no in-flight bytes acked)", got, initialCwnd)
	}

	// Ack the outstanding ack-eliciting packet together with a fresh one; the
	// new largest packet produces a sample and the in-flight bytes grow cwnd.
	send(t, r, c, SpaceApplication, 2, 1200, true, ECTNotECT)
	c.Advance(10 * time.Millisecond)
	out = receiveAck(t, r, c, SpaceApplication, AckFrame{Ranges: []PacketNumberRange{
		{Smallest: 0, Largest: 0},
		{Smallest: 2, Largest: 2},
	}})
	if !out.RTTUpdated {
		t.Error("ack-eliciting packet should produce an RTT sample")
	}
	if got := r.BytesInFlight(); got != 0 {
		t.Errorf("bytes in flight = %d, want 0", got)
	}
	beforePadding := r.CongestionWindow()

	// A PADDING-only packet is in flight but not ack-eliciting.
	sendPacket(t, r, c, SentPacket{
		Space:        SpaceApplication,
		PacketNumber: 3,
		Size:         100,
		AckEliciting: false,
		InFlight:     true,
	})
	if got := r.BytesInFlight(); got != 100 {
		t.Errorf("bytes in flight = %d, want 100", got)
	}
	if _, ok := r.NextTimer(); ok {
		t.Error("PADDING-only packet must not arm a PTO")
	}
	if got := r.AckElicitingInFlight(SpaceApplication); got != 0 {
		t.Errorf("ack-eliciting in flight = %d, want 0", got)
	}

	c.Advance(10 * time.Millisecond)
	out = ackOne(t, r, c, SpaceApplication, 3)
	if out.RTTUpdated {
		t.Error("PADDING-only packet must not produce an RTT sample")
	}
	if got := r.BytesInFlight(); got != 0 {
		t.Errorf("bytes in flight = %d, want 0", got)
	}
	if got := r.CongestionWindow(); got <= beforePadding {
		t.Errorf("congestion window = %d, want growth from in-flight ACK", got)
	}
}

func TestValidationErrors(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())

	if err := r.OnPacketSent(c.Now(), SentPacket{Space: SpaceID(9), PacketNumber: 0, Size: 1200}); !errors.Is(err, ErrUnknownSpace) {
		t.Errorf("unknown space error = %v", err)
	}
	if err := r.OnPacketSent(c.Now(), SentPacket{Space: SpaceInitial, PacketNumber: 0, Size: 0, AckEliciting: true}); !errors.Is(err, ErrInvalidPacketSize) {
		t.Errorf("zero size error = %v", err)
	}
	if err := r.OnPacketSent(c.Now(), SentPacket{Space: SpaceInitial, PacketNumber: 0, Size: 1200, ECN: ECNCodepoint(9)}); !errors.Is(err, ErrInvalidECN) {
		t.Errorf("invalid ECN error = %v", err)
	}

	send(t, r, c, SpaceInitial, 5, 1200, true, ECTNotECT)
	if err := r.OnPacketSent(c.Now(), SentPacket{Space: SpaceInitial, PacketNumber: 5, Size: 1200}); !errors.Is(err, ErrPacketNumberNotIncreasing) {
		t.Errorf("duplicate packet number error = %v", err)
	}
	if err := r.OnPacketSent(c.Now(), SentPacket{Space: SpaceInitial, PacketNumber: 4, Size: 1200}); !errors.Is(err, ErrPacketNumberNotIncreasing) {
		t.Errorf("decreasing packet number error = %v", err)
	}

	if _, err := r.OnAckReceived(c.Now(), SpaceInitial, AckFrame{}); !errors.Is(err, ErrInvalidAckFrame) {
		t.Errorf("empty ACK error = %v", err)
	}
	if _, err := r.OnAckReceived(c.Now(), SpaceInitial, AckFrame{Ranges: []PacketNumberRange{{5, 4}}}); !errors.Is(err, ErrInvalidAckFrame) {
		t.Errorf("reversed range error = %v", err)
	}
	if _, err := r.OnAckReceived(c.Now(), SpaceInitial, AckFrame{
		Ranges:   []PacketNumberRange{{0, 0}},
		AckDelay: -time.Millisecond,
	}); !errors.Is(err, ErrInvalidAckFrame) {
		t.Errorf("negative ack delay error = %v", err)
	}

	empty, emptyClock := newTestRecovery(t, testConfig())
	if _, err := empty.OnLossDetectionTimeout(emptyClock.Now()); !errors.Is(err, ErrNoTimer) {
		t.Errorf("no timer error = %v", err)
	}
	c.Advance(10 * time.Millisecond)
	if _, err := r.OnLossDetectionTimeout(c.Now()); !errors.Is(err, ErrTimerNotExpired) {
		t.Errorf("timer not expired error = %v", err)
	}

	if _, err := New(Config{InitialRTT: -time.Second}); !errors.Is(err, ErrInvalidConfig) {
		t.Errorf("negative initial RTT error = %v", err)
	}
}

func TestACKFrameNormalization(t *testing.T) {
	frame := AckFrame{Ranges: []PacketNumberRange{
		{Smallest: 10, Largest: 12},
		{Smallest: 3, Largest: 3},
		{Smallest: 4, Largest: 5},
	}}
	if err := frame.normalize(); err != nil {
		t.Fatalf("normalize: %v", err)
	}
	if len(frame.Ranges) != 2 {
		t.Fatalf("ranges = %v, want two merged ranges", frame.Ranges)
	}
	if frame.Ranges[0] != (PacketNumberRange{Smallest: 3, Largest: 5}) {
		t.Errorf("first range = %+v, want {3 5}", frame.Ranges[0])
	}
	if frame.LargestAcked() != 12 {
		t.Errorf("largest acked = %d, want 12", frame.LargestAcked())
	}
	if !frame.Contains(4) || !frame.Contains(11) || frame.Contains(6) {
		t.Error("Contains mismatch")
	}
}

func TestNewDefaultsAndConfigValidation(t *testing.T) {
	r, err := New(Config{})
	if err != nil {
		t.Fatalf("New(Config{}): %v", err)
	}
	if got := r.CongestionWindow(); got != InitialCongestionWindow(DefaultMaxDatagramSize) {
		t.Errorf("initial congestion window = %d, want %d", got, InitialCongestionWindow(DefaultMaxDatagramSize))
	}
	// 2 * kInitialRtt = 999ms for the default 333ms initial RTT.
	wantDuration(t, "default PTO period", r.PTOPeriod(), 999*time.Millisecond)

	for _, cfg := range []Config{
		{MaxDatagramSize: -1},
		{MaxAckDelay: -time.Millisecond},
		{ProbesPerPTO: -1},
	} {
		if _, err := New(cfg); !errors.Is(err, ErrInvalidConfig) {
			t.Errorf("New(%+v) error = %v, want ErrInvalidConfig", cfg, err)
		}
	}

	cfg := testConfig()
	cfg.ProbesPerPTO = 9
	clamped, err := New(cfg)
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	clock := newFakeClock()
	if err := clamped.OnPacketSent(clock.Now(), SentPacket{
		Space: SpaceInitial, PacketNumber: 0, Size: 1200, AckEliciting: true,
	}); err != nil {
		t.Fatalf("OnPacketSent: %v", err)
	}
	clock.Advance(300 * time.Millisecond)
	out, err := clamped.OnLossDetectionTimeout(clock.Now())
	if err != nil {
		t.Fatalf("OnLossDetectionTimeout: %v", err)
	}
	if out.ProbePackets != 2 {
		t.Errorf("probe packets = %d, want 2", out.ProbePackets)
	}
}

func TestLossDetectionDelayGranularityFloor(t *testing.T) {
	r, _ := newTestRecovery(t, Config{InitialRTT: time.Nanosecond, MaxAckDelay: 25 * time.Millisecond})
	wantDuration(t, "loss detection delay", r.LossDetectionDelay(), Granularity)
}

func TestPTOPeriodSaturates(t *testing.T) {
	r, _ := newTestRecovery(t, testConfig())
	r.ptoCount = 1000
	if got := r.PTOPeriod(); got != maxPTOPeriod {
		t.Errorf("PTO period = %v, want saturated %v", got, maxPTOPeriod)
	}
}

func TestHistoryIsBounded(t *testing.T) {
	r, _ := newTestRecovery(t, testConfig())
	r.ackedTimes = make([]time.Time, maxHistorySamples+10)
	r.lostTimes = make([]time.Time, maxHistorySamples+5)
	r.trimHistory()
	if got := len(r.ackedTimes); got != maxHistorySamples {
		t.Errorf("acked history = %d, want %d", got, maxHistorySamples)
	}
	if got := len(r.lostTimes); got != maxHistorySamples {
		t.Errorf("lost history = %d, want %d", got, maxHistorySamples)
	}
}
