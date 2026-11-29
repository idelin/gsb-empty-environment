package bmp

import (
	"errors"
	"testing"
)

func statsMessage(ph PeerHeader, counters ...StatCounter) *Message {
	return &Message{Stats: &StatsReport{Peer: ph, Counters: counters}}
}

func TestStatsCounterMonotonicAndGauge(t *testing.T) {
	mon := monitorWithInitiation()
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	if err := mon.HandleMessage(testPeerUp(ph)); err != nil {
		t.Fatal(err)
	}

	if err := mon.HandleMessage(statsMessage(ph,
		StatCounter{Type: StatRejectedPrefixes, Value: 10},
		StatCounter{Type: StatRoutesInAdjRIBIn, Value: 100},
	)); err != nil {
		t.Fatal(err)
	}
	if err := mon.HandleMessage(statsMessage(ph,
		StatCounter{Type: StatRejectedPrefixes, Value: 15},
		StatCounter{Type: StatRoutesInAdjRIBIn, Value: 90},
	)); err != nil {
		t.Fatal(err)
	}

	counter, ok := mon.Stat(ph.Key(), StatRejectedPrefixes, 0, 0)
	if !ok || counter.Kind != StatKindCounter || counter.Value != 15 || counter.Delta != 5 || counter.Reset {
		t.Fatalf("counter sample wrong: %+v", counter)
	}
	gauge, ok := mon.Stat(ph.Key(), StatRoutesInAdjRIBIn, 0, 0)
	if !ok || gauge.Kind != StatKindGauge || gauge.Value != 90 || gauge.Delta != 0 {
		t.Fatalf("gauge sample wrong: %+v", gauge)
	}

	// Counter reset (value decreases) must be flagged.
	if err := mon.HandleMessage(statsMessage(ph,
		StatCounter{Type: StatRejectedPrefixes, Value: 2},
	)); err != nil {
		t.Fatal(err)
	}
	counter, _ = mon.Stat(ph.Key(), StatRejectedPrefixes, 0, 0)
	if !counter.Reset || counter.Delta != 2 {
		t.Fatalf("reset not detected: %+v", counter)
	}
}

func TestStatsPerAFISAFIRoundTrip(t *testing.T) {
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	msg := statsMessage(ph, StatCounter{
		Type: StatRoutesPerAFISAFIAdjIn, AFI: AFIIPv6, SAFI: SAFIUnicast, Value: 42,
	})
	raw, err := msg.Encode()
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := Decode(raw)
	if err != nil {
		t.Fatal(err)
	}
	if len(decoded.Stats.Counters) != 1 {
		t.Fatalf("counters = %d", len(decoded.Stats.Counters))
	}
	c := decoded.Stats.Counters[0]
	if c.AFI != AFIIPv6 || c.SAFI != SAFIUnicast || c.Value != 42 {
		t.Fatalf("per-AFI stat wrong: %+v", c)
	}
}

func TestStatsMalformedRejected(t *testing.T) {
	ph := testPeerHeader(PeerTypeGlobalInstance, 0, 65001, "192.0.2.10")
	raw, err := statsMessage(ph, StatCounter{Type: StatRejectedPrefixes, Value: 1}).Encode()
	if err != nil {
		t.Fatal(err)
	}
	// Keep framing intact but use an unsupported counter width to prove strict
	// width validation independent of slice bounds checks.
	corruptAt := len(raw) - 8
	raw[corruptAt+3] = 7
	raw = append(raw, 0, 0, 0)
	be.PutUint32(raw[1:5], be.Uint32(raw[1:5])+3)
	if _, err := Decode(raw); !errors.Is(err, ErrInvalidStats) {
		t.Fatalf("malformed stat: %v", err)
	}
}
