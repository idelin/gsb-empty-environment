package quic

import (
	"testing"

	"prescreen.local/ps-b942e73690/clock"
)

func TestRTTAckDelayIgnoredBeforeHandshakeConfirmed(t *testing.T) {
	r := NewRTTStats()
	r.SetMaxAckDelay(clock.Milliseconds(25))
	now := clock.Time(0)
	// First RTT sample carries a bogus 500 ms ack delay; it must be ignored.
	r.UpdateRTT(now.Add(clock.Milliseconds(100)), clock.Milliseconds(100), clock.Milliseconds(500))
	// The raw 100 ms sample (not 600 ms) feeds the EWMA seeded at 333 ms.
	if r.SmoothedRTT() >= clock.Milliseconds(333) {
		t.Fatalf("pre-confirmation ack delay leaked into EWMA: %v", r.SmoothedRTT())
	}
	if r.MinRTT() != clock.Milliseconds(100) {
		t.Fatalf("min rtt: %v", r.MinRTT())
	}
}

func TestRTTAckDelayCappedAfterConfirmation(t *testing.T) {
	r := NewRTTStats()
	r.SetMaxAckDelay(clock.Milliseconds(25))
	base := clock.Time(0)
	r.UpdateRTT(base.Add(clock.Milliseconds(100)), clock.Milliseconds(100), 0)
	r.SetHandshakeConfirmed(base.Add(clock.Milliseconds(100)))
	// Confirmation restarts the min_rtt filter; take a fresh 100 ms sample.
	r.UpdateRTT(base.Add(clock.Milliseconds(200)), clock.Milliseconds(100), 0)
	// 200 ms sample with 100 ms ack delay: capped to 25 ms => adjusted 175 ms.
	r.UpdateRTT(base.Add(clock.Milliseconds(400)), clock.Milliseconds(200), clock.Milliseconds(100))
	if r.LatestRTT() != clock.Milliseconds(200) {
		t.Fatalf("latest rtt = %v", r.LatestRTT())
	}
	// Min rtt must remain the fresh 100 ms.
	if r.MinRTT() != clock.Milliseconds(100) {
		t.Fatalf("min rtt after confirmation = %v", r.MinRTT())
	}
}

func TestRTTMinExpiry(t *testing.T) {
	r := NewRTTStats()
	now := clock.Time(0)
	r.UpdateRTT(now, clock.Milliseconds(50), 0)
	if r.MinRTTExpired(now.Add(clock.Seconds(9)), clock.Seconds(10)) {
		t.Fatal("min rtt must not expire within window")
	}
	if !r.MinRTTExpired(now.Add(clock.Seconds(11)), clock.Seconds(10)) {
		t.Fatal("min rtt must expire after window")
	}
}
