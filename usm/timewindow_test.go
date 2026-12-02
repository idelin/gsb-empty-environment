package usm

import "testing"

func TestAuthoritativeWindowBoundariesAndReports(t *testing.T) {
	clock := NewManualClock(1000)
	window := NewAuthoritativeWindow([]byte("agent-engine"), 7, clock)

	accepted := []Timing{
		{Boots: 7, Time: 850},
		{Boots: 7, Time: 1150},
		{Boots: 7, Time: 1000},
	}
	for _, timing := range accepted {
		if report := window.Check(timing); report != nil {
			t.Fatalf("timing %+v rejected at boundary: %+v", timing, report)
		}
	}
	if got := window.LatestReceivedTime(); got != 1150 {
		t.Fatalf("latest received time = %d, want 1150", got)
	}

	cases := []struct {
		name    string
		timing  Timing
		kind    string
		counter uint64
	}{
		{name: "151 seconds old", timing: Timing{Boots: 7, Time: 849}, kind: ViolationClockDrift, counter: 1},
		{name: "151 seconds future", timing: Timing{Boots: 7, Time: 1151}, kind: ViolationClockDrift, counter: 2},
		{name: "boots behind", timing: Timing{Boots: 6, Time: 1000}, kind: ViolationBootsBehind, counter: 3},
		{name: "boots ahead", timing: Timing{Boots: 8, Time: 1000}, kind: ViolationBootsMismatch, counter: 4},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			report := window.Check(tc.timing)
			if report == nil {
				t.Fatal("expected time-window report")
			}
			if report.OID != OIDUsmStatsNotInTimeWindows {
				t.Fatalf("OID = %s, want %s", report.OID, OIDUsmStatsNotInTimeWindows)
			}
			if report.Kind != tc.kind {
				t.Fatalf("kind = %q, want %q", report.Kind, tc.kind)
			}
			if report.Counter != tc.counter {
				t.Fatalf("counter = %d, want %d", report.Counter, tc.counter)
			}
		})
	}

	clock.Advance(151)
	report := window.Check(Timing{Boots: 7, Time: 1000})
	if report == nil || report.Kind != ViolationClockDrift || report.Counter != 5 {
		t.Fatalf("drift after clock advance report = %+v", report)
	}

	clock.Set(1150)
	if report := window.Check(Timing{Boots: 7, Time: 1000}); report != nil {
		t.Fatalf("exact 150-second boundary must accept: %+v", report)
	}
}

func TestAuthoritativeBootsMaxLatchAndReconfiguration(t *testing.T) {
	clock := NewManualClock(42)
	window := NewAuthoritativeWindow([]byte("latched-engine"), MaxEngineBoots, clock)
	if !window.Latched() {
		t.Fatal("window should be latched when boots is MaxEngineBoots")
	}

	report := window.Check(Timing{Boots: MaxEngineBoots, Time: 42})
	if report == nil || report.Kind != ViolationBootsLatched {
		t.Fatalf("expected latch report, got %+v", report)
	}
	if report.OID != OIDUsmStatsNotInTimeWindows || report.Counter != 1 {
		t.Fatalf("unexpected latch report: %+v", report)
	}
	if err := window.Reconfigure([]byte("new-engine-id"), MaxEngineBoots); err != ErrBootsLatched {
		t.Fatalf("Reconfigure with max boots error = %v, want ErrBootsLatched", err)
	}
	if err := window.Reconfigure([]byte("new-engine-id"), 1); err != nil {
		t.Fatalf("administrative reconfiguration failed: %v", err)
	}
	if window.Latched() {
		t.Fatal("latch remains set after reconfiguration")
	}
	if report := window.Check(Timing{Boots: 1, Time: 42}); report != nil {
		t.Fatalf("reconfigured engine rejected valid timing: %+v", report)
	}
}

func TestAuthoritativeRebootReachesLatchBoundary(t *testing.T) {
	clock := NewManualClock(9)
	window := NewAuthoritativeWindow([]byte("reboot-engine"), MaxEngineBoots-1, clock)
	if err := window.Reboot(); err != nil {
		t.Fatalf("reboot to maximum counter failed: %v", err)
	}
	if !window.Latched() {
		t.Fatal("counter at MaxEngineBoots must be latched")
	}
	if err := window.Reboot(); err != ErrBootsLatched {
		t.Fatalf("reboot past latch error = %v, want ErrBootsLatched", err)
	}
	report := window.Check(Timing{Boots: MaxEngineBoots, Time: 9})
	if report == nil || report.Kind != ViolationBootsLatched || report.Counter != 1 {
		t.Fatalf("expected latch report after reboot boundary, got %+v", report)
	}
}

func TestNonAuthoritativeSyncUpdateRollbackAndResync(t *testing.T) {
	clock := NewManualClock(500)
	sync := NewNonAuthoritativeSync([]byte("agent"), clock)

	if violation := sync.ApplyReport(Timing{Boots: 3, Time: 500}); violation != nil {
		t.Fatalf("initial sync failed: %+v", violation)
	}
	if timing := sync.Snapshot(); timing != (Timing{Boots: 3, Time: 500}) {
		t.Fatalf("snapshot = %+v", timing)
	}
	if sync.LatestReceivedTime() != 500 {
		t.Fatalf("latest = %d, want 500", sync.LatestReceivedTime())
	}

	clock.Advance(100)
	if got := sync.OutgoingTiming(); got != (Timing{Boots: 3, Time: 600}) {
		t.Fatalf("outgoing timing = %+v, want {3 600}", got)
	}

	if violation := sync.ApplyReport(Timing{Boots: 3, Time: 449}); violation == nil ||
		violation.Kind != ViolationClockDrift {
		t.Fatalf("stale report at 151 seconds should fail, got %+v", violation)
	}
	if sync.LatestReceivedTime() != 500 {
		t.Fatalf("stale report rolled latest back to %d", sync.LatestReceivedTime())
	}

	if violation := sync.ApplyReport(Timing{Boots: 3, Time: 450}); violation != nil {
		t.Fatalf("exact 150-second old report should be accepted by update rule: %+v", violation)
	}

	if violation := sync.ApplyReport(Timing{Boots: 2, Time: 999}); violation == nil ||
		violation.Kind != ViolationBootsBehind {
		t.Fatalf("older boots must report behind, got %+v", violation)
	}

	if violation := sync.ApplyReport(Timing{Boots: 4, Time: 700}); violation != nil {
		t.Fatalf("reboot/newer boots should resync: %+v", violation)
	}
	if got := sync.Snapshot(); got != (Timing{Boots: 4, Time: 700}) {
		t.Fatalf("post-reboot snapshot = %+v", got)
	}
}
