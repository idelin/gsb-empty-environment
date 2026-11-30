package quic

import (
	"testing"
	"time"
)

func newECNRecovery(t *testing.T) (*Recovery, *fakeClock) {
	t.Helper()
	cfg := testConfig()
	cfg.ECNEnabled = true
	return newTestRecovery(t, cfg)
}

func TestECNValidCEProducesCongestionEvent(t *testing.T) {
	r, c := newECNRecovery(t)

	send(t, r, c, SpaceApplication, 0, 1200, true, ECT0)
	send(t, r, c, SpaceApplication, 1, 1200, true, ECT0)
	c.Advance(100 * time.Millisecond)
	out := receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges: []PacketNumberRange{{0, 1}},
		ECN:    &ECNCounts{ECT0: 2},
	})
	if out.ECNFailed {
		t.Fatalf("unexpected ECN failure: %v", out.ECNFailure)
	}
	if got := r.ECNState(); got != ECNStateCapable {
		t.Fatalf("ECN state = %v, want capable", got)
	}

	send(t, r, c, SpaceApplication, 2, 1200, true, ECT0)
	send(t, r, c, SpaceApplication, 3, 1200, true, ECT0)
	c.Advance(100 * time.Millisecond)
	before := r.CongestionWindow()
	out = receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges: []PacketNumberRange{{2, 3}},
		ECN:    &ECNCounts{ECT0: 3, CE: 1},
	})
	if out.ECNFailed {
		t.Fatalf("unexpected ECN failure: %v", out.ECNFailure)
	}
	if out.CEIncrement != 1 {
		t.Errorf("CE increment = %d, want 1", out.CEIncrement)
	}
	if !out.CongestionEvent {
		t.Error("a valid ECN-CE increase must report a congestion event")
	}
	if got := r.CongestionWindow(); got >= before {
		t.Errorf("congestion window = %d, want a reduction below %d", got, before)
	}
	if got := r.ECNState(); got != ECNStateCapable {
		t.Errorf("ECN state = %v, want capable", got)
	}
	if len(out.Lost) != 0 {
		t.Errorf("ECN-CE must not declare packet loss: %v", out.Lost)
	}
}

func TestECNUnderCountDisablesECN(t *testing.T) {
	r, c := newECNRecovery(t)

	for pn := PacketNumber(0); pn < 3; pn++ {
		send(t, r, c, SpaceApplication, pn, 1200, true, ECT0)
	}
	c.Advance(100 * time.Millisecond)
	out := receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges: []PacketNumberRange{{0, 2}},
		ECN:    &ECNCounts{ECT0: 2},
	})
	if !out.ECNFailed {
		t.Fatal("expected ECN validation failure")
	}
	if out.ECNFailure != ECNFailureUnderCount {
		t.Errorf("failure reason = %v, want under-count", out.ECNFailure)
	}
	if r.ECNState() != ECNStateFailed {
		t.Errorf("ECN state = %v, want failed", r.ECNState())
	}
	if r.ECNEnabled() {
		t.Error("ECN should be disabled after a validation failure")
	}
	if out.CongestionEvent {
		t.Error("invalid ECN counts must not produce a congestion event")
	}
}

func TestECNCounterRegressionDisablesECN(t *testing.T) {
	r, c := newECNRecovery(t)

	send(t, r, c, SpaceApplication, 0, 1200, true, ECT0)
	c.Advance(100 * time.Millisecond)
	out := receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges: []PacketNumberRange{{0, 0}},
		ECN:    &ECNCounts{ECT0: 1},
	})
	if out.ECNFailed {
		t.Fatalf("unexpected initial failure: %v", out.ECNFailure)
	}

	send(t, r, c, SpaceApplication, 1, 1200, true, ECT0)
	c.Advance(100 * time.Millisecond)
	out = receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges: []PacketNumberRange{{1, 1}},
		ECN:    &ECNCounts{ECT0: 0},
	})
	if !out.ECNFailed {
		t.Fatal("expected ECN validation failure")
	}
	if out.ECNFailure != ECNFailureRegression {
		t.Errorf("failure reason = %v, want regression", out.ECNFailure)
	}
	if r.ECNEnabled() {
		t.Error("ECN should be disabled after a counter regression")
	}
}

func TestECNNonECNPacketCountedDisablesECN(t *testing.T) {
	r, c := newECNRecovery(t)

	send(t, r, c, SpaceApplication, 0, 1200, true, ECTNotECT)
	send(t, r, c, SpaceApplication, 1, 1200, true, ECTNotECT)
	c.Advance(100 * time.Millisecond)
	out := receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges: []PacketNumberRange{{0, 1}},
		ECN:    &ECNCounts{ECT0: 1},
	})
	if !out.ECNFailed {
		t.Fatal("expected ECN validation failure")
	}
	if out.ECNFailure != ECNFailureNonECNCounted {
		t.Errorf("failure reason = %v, want non-ECN packet counted", out.ECNFailure)
	}
	if r.ECNEnabled() {
		t.Error("ECN should be disabled when a non-ECN packet is counted")
	}
}

func TestECNForgedCEDisablesECN(t *testing.T) {
	r, c := newECNRecovery(t)

	send(t, r, c, SpaceApplication, 0, 1200, true, ECT0)
	send(t, r, c, SpaceApplication, 1, 1200, true, ECT0)
	c.Advance(100 * time.Millisecond)
	before := r.CongestionWindow()
	out := receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges: []PacketNumberRange{{0, 1}},
		ECN:    &ECNCounts{CE: 3},
	})
	if !out.ECNFailed {
		t.Fatal("expected ECN validation failure")
	}
	if out.ECNFailure != ECNFailureForgedCE {
		t.Errorf("failure reason = %v, want forged ECN-CE", out.ECNFailure)
	}
	if out.CongestionEvent {
		t.Error("forged ECN-CE must not produce a congestion event")
	}
	if got := r.CongestionWindow(); got < before {
		t.Errorf("congestion window = %d, must not shrink below %d on forged CE", got, before)
	}
	if r.ECNEnabled() {
		t.Error("ECN should be disabled after forged CE counts")
	}
}

func TestECNMissingCountsWithMarkedPackets(t *testing.T) {
	r, c := newECNRecovery(t)

	send(t, r, c, SpaceApplication, 0, 1200, true, ECT1)
	c.Advance(100 * time.Millisecond)
	out := receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges: []PacketNumberRange{{0, 0}},
	})
	if !out.ECNFailed || out.ECNFailure != ECNFailureUnderCount {
		t.Fatalf("outcome = %+v, want under-count failure", out)
	}
	if r.ECNState() != ECNStateFailed {
		t.Errorf("ECN state = %v, want failed", r.ECNState())
	}
}

func TestECNDisabledIgnoresCounters(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())

	send(t, r, c, SpaceApplication, 0, 1200, true, ECT0)
	c.Advance(100 * time.Millisecond)
	out := receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges: []PacketNumberRange{{0, 0}},
		ECN:    &ECNCounts{CE: 100},
	})
	if out.ECNFailed {
		t.Errorf("ECN disabled but validation ran: %v", out.ECNFailure)
	}
	if out.CongestionEvent {
		t.Error("ECN disabled must not report congestion from ECN counts")
	}
	if r.ECNState() != ECNStateDisabled {
		t.Errorf("ECN state = %v, want disabled", r.ECNState())
	}
}

func TestECNPerSpaceCounters(t *testing.T) {
	r, c := newECNRecovery(t)

	send(t, r, c, SpaceInitial, 0, 1200, true, ECT0)
	c.Advance(50 * time.Millisecond)
	out := receiveAck(t, r, c, SpaceInitial, AckFrame{
		Ranges: []PacketNumberRange{{0, 0}},
		ECN:    &ECNCounts{ECT0: 1},
	})
	if out.ECNFailed {
		t.Fatalf("unexpected Initial-space failure: %v", out.ECNFailure)
	}

	// Application Data starts its own counter at zero; a count of one for one
	// ECT(0) packet must validate rather than be compared with Initial.
	send(t, r, c, SpaceApplication, 0, 1200, true, ECT0)
	c.Advance(50 * time.Millisecond)
	out = receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges: []PacketNumberRange{{0, 0}},
		ECN:    &ECNCounts{ECT0: 1},
	})
	if out.ECNFailed {
		t.Fatalf("unexpected Application-space failure: %v", out.ECNFailure)
	}
	if r.ECNState() != ECNStateCapable {
		t.Errorf("ECN state = %v, want capable", r.ECNState())
	}
}

func TestECNCombinedECTCountsAllowRemarking(t *testing.T) {
	r, c := newECNRecovery(t)

	send(t, r, c, SpaceApplication, 0, 1200, true, ECT0)
	send(t, r, c, SpaceApplication, 1, 1200, true, ECT1)
	c.Advance(100 * time.Millisecond)
	out := receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges: []PacketNumberRange{{0, 1}},
		// The network re-marked ECT(1) as ECT(0); the combined ECT total is
		// still within the number of newly acknowledged ECT packets.
		ECN: &ECNCounts{ECT0: 2},
	})
	if out.ECNFailed {
		t.Fatalf("combined ECT counts must validate, got %v", out.ECNFailure)
	}
	if got := r.ECNState(); got != ECNStateCapable {
		t.Errorf("ECN state = %v, want capable", got)
	}
}

func TestECNNeedsMarkedPacketsToBecomeCapable(t *testing.T) {
	r, c := newECNRecovery(t)

	send(t, r, c, SpaceApplication, 0, 1200, true, ECTNotECT)
	c.Advance(100 * time.Millisecond)
	out := receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges: []PacketNumberRange{{0, 0}},
		ECN:    &ECNCounts{},
	})
	if out.ECNFailed {
		t.Fatalf("unexpected ECN failure: %v", out.ECNFailure)
	}
	if got := r.ECNState(); got != ECNStateTesting {
		t.Errorf("ECN state = %v, want still testing without marked packets", got)
	}
}
