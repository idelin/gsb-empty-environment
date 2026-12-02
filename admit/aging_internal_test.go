package admit

import (
	"testing"
	"time"
)

// TestAgedPriorityFormula verifies the anti-starvation boost: a long-waiting
// low-priority job overtakes a shorter-waiting higher-priority job once the
// accumulated aging boost is large enough.
func TestAgedPriorityFormula(t *testing.T) {
	m := &Manager{cfg: Config{AgingInterval: time.Second}}
	base := time.Unix(1_700_000_000, 0)

	oldLow := &Job{Priority: 1, SwappedAt: base}
	recentHigh := &Job{Priority: 5, SwappedAt: base.Add(10 * time.Second)}
	now := base.Add(20 * time.Second)

	if got := m.agedPriorityLocked(oldLow, now); got != 21 {
		t.Fatalf("old low aged priority=%d want 21 (1 + 20s/1s)", got)
	}
	if got := m.agedPriorityLocked(recentHigh, now); got != 15 {
		t.Fatalf("recent high aged priority=%d want 15 (5 + 10s/1s)", got)
	}
	if m.agedPriorityLocked(oldLow, now) <= m.agedPriorityLocked(recentHigh, now) {
		t.Fatal("aging must let the long-waiting low-priority job overtake")
	}

	// Negative clock skew is clamped to zero wait.
	skewed := &Job{Priority: 3, SwappedAt: now.Add(time.Second)}
	if got := m.agedPriorityLocked(skewed, now); got != 3 {
		t.Fatalf("clock skew aged priority=%d want 3", got)
	}
}
