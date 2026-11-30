package quic

import (
	"testing"
	"time"
)

func TestRTTFirstSampleIgnoresAckDelay(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())
	send(t, r, c, SpaceApplication, 0, 1200, true, ECTNotECT)
	c.Advance(100 * time.Millisecond)

	out := receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges:   []PacketNumberRange{{Smallest: 0, Largest: 0}},
		AckDelay: 10 * time.Millisecond,
	})
	if !out.RTTUpdated {
		t.Fatal("expected an RTT sample")
	}
	st := r.RTTStats()
	wantDuration(t, "latest_rtt", st.LatestRTT, 100*time.Millisecond)
	wantDuration(t, "smoothed_rtt", st.SmoothedRTT, 100*time.Millisecond)
	wantDuration(t, "rttvar", st.RTTVar, 50*time.Millisecond)
	wantDuration(t, "min_rtt", st.MinRTT, 100*time.Millisecond)
}

func TestRTTAppAckDelayIsClampedAndSubtracted(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())

	send(t, r, c, SpaceApplication, 0, 1200, true, ECTNotECT)
	c.Advance(100 * time.Millisecond)
	receiveAck(t, r, c, SpaceApplication, AckFrame{Ranges: []PacketNumberRange{{0, 0}}})

	// latest_rtt = 150ms, ack_delay = 10ms -> adjusted_rtt = 140ms.
	c.Advance(10 * time.Millisecond)
	send(t, r, c, SpaceApplication, 1, 1200, true, ECTNotECT)
	c.Advance(150 * time.Millisecond)
	out := receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges:   []PacketNumberRange{{1, 1}},
		AckDelay: 10 * time.Millisecond,
	})
	if !out.RTTUpdated {
		t.Fatal("expected RTT sample")
	}
	st := r.RTTStats()
	wantDuration(t, "smoothed_rtt", st.SmoothedRTT, 105*time.Millisecond)
	wantDuration(t, "rttvar", st.RTTVar, 47500*time.Microsecond)

	// ack_delay of 1s is clamped to max_ack_delay = 25ms -> adjusted = 125ms.
	c.Advance(10 * time.Millisecond)
	send(t, r, c, SpaceApplication, 2, 1200, true, ECTNotECT)
	c.Advance(150 * time.Millisecond)
	receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges:   []PacketNumberRange{{2, 2}},
		AckDelay: time.Second,
	})
	st = r.RTTStats()
	wantDuration(t, "smoothed_rtt", st.SmoothedRTT, 107500*time.Microsecond)
	wantDuration(t, "rttvar", st.RTTVar, 40625*time.Microsecond)
	wantDuration(t, "min_rtt", st.MinRTT, 100*time.Millisecond)
}

func TestRTTHandshakeIgnoresAckDelay(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())

	send(t, r, c, SpaceHandshake, 0, 1200, true, ECTNotECT)
	c.Advance(50 * time.Millisecond)
	receiveAck(t, r, c, SpaceHandshake, AckFrame{
		Ranges:   []PacketNumberRange{{0, 0}},
		AckDelay: 20 * time.Millisecond,
	})
	wantDuration(t, "first sample", r.RTTStats().SmoothedRTT, 50*time.Millisecond)

	send(t, r, c, SpaceHandshake, 1, 1200, true, ECTNotECT)
	c.Advance(150 * time.Millisecond)
	receiveAck(t, r, c, SpaceHandshake, AckFrame{
		Ranges:   []PacketNumberRange{{1, 1}},
		AckDelay: 20 * time.Millisecond,
	})
	st := r.RTTStats()
	wantDuration(t, "ack delay must be ignored", st.SmoothedRTT, 62500*time.Microsecond)
	wantDuration(t, "rttvar", st.RTTVar, 43750*time.Microsecond)
}

func TestRTTNoSubtractionBelowMinRTT(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())

	send(t, r, c, SpaceApplication, 0, 1200, true, ECTNotECT)
	c.Advance(50 * time.Millisecond)
	receiveAck(t, r, c, SpaceApplication, AckFrame{Ranges: []PacketNumberRange{{0, 0}}})

	// 60ms is below min_rtt + clamped ack_delay (75ms), so no subtraction.
	send(t, r, c, SpaceApplication, 1, 1200, true, ECTNotECT)
	c.Advance(60 * time.Millisecond)
	receiveAck(t, r, c, SpaceApplication, AckFrame{
		Ranges:   []PacketNumberRange{{1, 1}},
		AckDelay: 25 * time.Millisecond,
	})
	st := r.RTTStats()
	wantDuration(t, "smoothed_rtt", st.SmoothedRTT, 51250*time.Microsecond)
	wantDuration(t, "rttvar", st.RTTVar, 21250*time.Microsecond)
	wantDuration(t, "min_rtt", st.MinRTT, 50*time.Millisecond)
}

func TestRTTSampleConditions(t *testing.T) {
	r, c := newTestRecovery(t, testConfig())

	send(t, r, c, SpaceApplication, 0, 1200, true, ECTNotECT)
	c.Advance(10 * time.Millisecond)
	out := ackOne(t, r, c, SpaceApplication, 0)
	if !out.RTTUpdated {
		t.Fatal("expected first RTT sample")
	}

	// An ACK-only packet is not ack-eliciting, so even though it becomes the
	// largest acknowledged packet no RTT sample is generated.
	sendPacket(t, r, c, SentPacket{
		Space:        SpaceApplication,
		PacketNumber: 1,
		Size:         40,
		AckEliciting: false,
		InFlight:     false,
	})
	c.Advance(10 * time.Millisecond)
	out = ackOne(t, r, c, SpaceApplication, 1)
	if out.RTTUpdated {
		t.Fatal("ACK-only packet must not produce an RTT sample")
	}
	wantDuration(t, "latest_rtt unchanged", r.RTTStats().LatestRTT, 10*time.Millisecond)

	// A new largest ack-eliciting packet produces a sample.
	send(t, r, c, SpaceApplication, 2, 1200, true, ECTNotECT)
	send(t, r, c, SpaceApplication, 3, 1200, true, ECTNotECT)
	c.Advance(10 * time.Millisecond)
	out = ackOne(t, r, c, SpaceApplication, 3)
	if !out.RTTUpdated {
		t.Fatal("expected RTT sample for newly acknowledged largest packet")
	}
	wantDuration(t, "latest_rtt", r.RTTStats().LatestRTT, 10*time.Millisecond)

	// packet 2 is newly acknowledged but the frame's largest acknowledged
	// packet number (2) is not new, so no sample is taken.
	c.Advance(10 * time.Millisecond)
	out = ackOne(t, r, c, SpaceApplication, 2)
	if out.RTTUpdated {
		t.Fatal("sample must require a newly acknowledged largest_acked")
	}
	wantDuration(t, "latest_rtt unchanged", r.RTTStats().LatestRTT, 10*time.Millisecond)
}
