package swim_test

import (
	"math"
	"testing"
	"time"

	"prescreen.local/ps-627e9fc3d1/swim"
)

func TestConflictRuleIncarnationAndStatePrecedence(t *testing.T) {
	current := swim.Member{ID: "a", Incarnation: 3, State: swim.StateSuspect}

	if _, changed := swim.MergeMember(current, swim.Update{
		ID: "a", Incarnation: 2, State: swim.StateDead,
	}); changed {
		t.Fatal("lower incarnation must not change state")
	}

	merged, changed := swim.MergeMember(current, swim.Update{
		ID: "a", Incarnation: 3, State: swim.StateDead,
	})
	if !changed || merged.State != swim.StateDead {
		t.Fatalf("same incarnation Dead must override Suspect: changed=%v state=%s", changed, merged.State)
	}

	merged, changed = swim.MergeMember(swim.Member{ID: "a", Incarnation: 3, State: swim.StateAlive}, swim.Update{
		ID: "a", Incarnation: 3, State: swim.StateSuspect,
	})
	if !changed || merged.State != swim.StateSuspect {
		t.Fatalf("same incarnation Suspect must override Alive: %+v", merged)
	}

	merged, changed = swim.MergeMember(current, swim.Update{
		ID: "a", Incarnation: 4, State: swim.StateAlive,
	})
	if !changed || merged.Incarnation != 4 || merged.State != swim.StateAlive {
		t.Fatalf("higher incarnation must override all states: %+v", merged)
	}
}

func TestBroadcastTransmissionLimitFormula(t *testing.T) {
	cases := []struct {
		n, lambda float64
		base      float64
		want      int
	}{
		{1, 1, math.E, 1},
		{10, 4, 10, 4},
		{100, 4, 10, 8},
		{8, 2, 2, 6},
		{12, 1, math.E, 3},
	}
	for _, tc := range cases {
		got := swim.BroadcastTransmissionLimit(int(tc.n), tc.lambda, tc.base)
		if got != tc.want {
			t.Fatalf("BroadcastTransmissionLimit(n=%v lambda=%v base=%v)=%d, want %d", tc.n, tc.lambda, tc.base, got, tc.want)
		}
	}
}

func TestDogpileTimeoutLogarithmicAndBounded(t *testing.T) {
	cfg := swim.DogpileConfig{
		MinTimeout:              100 * time.Millisecond,
		MaxTimeout:              time.Second,
		SaturationConfirmations: 4,
	}
	if got := cfg.Timeout(1); got != time.Second {
		t.Fatalf("lone reporter timeout=%s, want %s", got, time.Second)
	}
	if got := cfg.Timeout(4); got != 100*time.Millisecond {
		t.Fatalf("saturated timeout=%s, want 100ms", got)
	}
	previous := cfg.Timeout(1)
	for confirmers := 2; confirmers <= 16; confirmers++ {
		current := cfg.Timeout(confirmers)
		if current > previous {
			t.Fatalf("timeout increased at %d: %s > %s", confirmers, current, previous)
		}
		if current < cfg.MinTimeout || current > cfg.MaxTimeout {
			t.Fatalf("timeout %s outside bounds [%s,%s]", current, cfg.MinTimeout, cfg.MaxTimeout)
		}
		previous = current
	}
}

func TestBroadcastQueueCoalescingBuddyAndTransmissionCap(t *testing.T) {
	queue := swim.NewBroadcastQueue(2, 2, 2)
	queue.SetClusterSize(8) // lambda*log2(8)=6

	queue.Add(swim.Update{ID: "b", Incarnation: 0, State: swim.StateSuspect, Reporter: "a"})
	queue.Add(swim.Update{ID: "c", Incarnation: 0, State: swim.StateAlive})
	queue.Add(swim.Update{ID: "b", Incarnation: 1, State: swim.StateAlive, Reporter: "b"})

	pending := queue.Pending()
	if len(pending) != 2 {
		t.Fatalf("coalesced queue length=%d, want 2", len(pending))
	}
	var coalescedB *swim.Update
	for i := range pending {
		if pending[i].ID == "b" {
			coalescedB = &pending[i]
		}
	}
	if coalescedB == nil || coalescedB.Incarnation != 1 || coalescedB.State != swim.StateAlive {
		t.Fatalf("newer rumor did not coalesce old one: %+v", pending)
	}

	// Re-add the Suspect rumor about destination b to verify buddy selection.
	queue.Add(swim.Update{ID: "b", Incarnation: 2, State: swim.StateSuspect, Reporter: "c"})
	batch := queue.TakeBatch("b", 2)
	if len(batch) != 2 || batch[0].ID != "b" || batch[0].State != swim.StateSuspect {
		t.Fatalf("buddy selector did not prioritize recipient suspicion: %+v", batch)
	}

	small := swim.NewBroadcastQueue(1, 2, 4)
	small.SetClusterSize(8) // limit 3
	small.Add(swim.Update{ID: "x", State: swim.StateAlive})
	for send := 1; send <= 3; send++ {
		batch := small.TakeBatch("", 4)
		if len(batch) != 1 {
			t.Fatalf("send %d: batch len=%d", send, len(batch))
		}
	}
	if small.Len() != 0 {
		t.Fatalf("entry remained after transmission budget: depth=%d", small.Len())
	}
	if batch := small.TakeBatch("", 4); len(batch) != 0 {
		t.Fatalf("evicted rumor returned: %+v", batch)
	}
}

func TestHealthScorerStretchesProportionalMultiplier(t *testing.T) {
	health := swim.NewHealthScorer(swim.DefaultHealthConfig())
	if got := health.Multiplier(); got != 1 {
		t.Fatalf("healthy multiplier=%v, want 1", got)
	}
	health.RecordSelfRefutation() // +2.5 => ratio .25 => multiplier 2.75
	if got := health.Multiplier(); math.Abs(got-2.75) > 1e-9 {
		t.Fatalf("multiplier after refutation=%v, want 2.75", got)
	}
	for i := 0; i < 20; i++ {
		health.RecordProbeTimeout()
	}
	if got := health.Multiplier(); got != 8 {
		t.Fatalf("saturated multiplier=%v, want 8", got)
	}
	health.RecordProbeSuccess()
	if health.Score() >= 10 {
		t.Fatalf("successful probe did not recover score: %v", health.Score())
	}
}
