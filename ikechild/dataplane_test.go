package ikechild_test

import (
	"testing"

	"prescreen.local/ps-ffecf0f8fb/ikechild"
)

// TestCoordinator_ESNBoundaryViaDataPlane drives the coordinator's inbound
// data-plane entry with a faithful counter crossing 2^32, exercising SPI
// lookup plus ESN high-bit inference, replay and stale rejection together.
func TestCoordinator_ESNBoundaryViaDataPlane(t *testing.T) {
	c := ikechild.NewCoordinator(ikechild.Config{WindowSize: 16})
	const localSPI ikechild.SPI = 0x00004242
	if _, err := c.InstallChild(localSPI, 0x00004343, nil, nil); err != nil {
		t.Fatalf("InstallChild: %v", err)
	}

	src := ikechild.NewSeqCounter(1<<32 - 6)
	var lastLow uint32
	for i := 0; i < 30; i++ {
		full, low := src.Next()
		lastLow = low
		res, err := c.InboundSequence(localSPI, low)
		if err != nil {
			t.Fatalf("inbound packet %d: %v", i, err)
		}
		if res.Verdict != ikechild.VerdictAccept || res.FullSeq != full {
			t.Fatalf("packet %d full=%#x result=%+v", i, full, res)
		}
	}

	replay, err := c.InboundSequence(localSPI, lastLow)
	if err != nil || replay.Verdict != ikechild.VerdictReplay {
		t.Fatalf("last packet replay: res=%+v err=%v", replay, err)
	}

	firstLow := uint32(1<<32 - 6)
	stale, err := c.InboundSequence(localSPI, firstLow)
	if err != nil {
		t.Fatalf("stale probe: %v", err)
	}
	if stale.Verdict != ikechild.VerdictStale {
		t.Fatalf("first packet after window slide verdict=%s full=%#x want stale", stale.Verdict, stale.FullSeq)
	}

	if _, err := c.InboundSequence(0x00009999, 1); err == nil {
		t.Fatal("unknown inbound SPI must return ErrUnknownSPI")
	}

	stats, ok := c.ActiveSA()
	if !ok || stats.Window.Replayed != 1 || stats.Window.Stale != 1 {
		t.Fatalf("window counters via SA view: ok=%v window=%+v", ok, stats.Window)
	}
}
