package stepup_test

import (
	"encoding/json"
	"math"
	"sync"
	"testing"
	"time"

	"formal.local/w05-f5a836c0bc/stepup"
)

func jsonNumber(text string) json.Number { return json.Number(text) }

func nanFloat() float64 { return math.NaN() }

// fixedBase is a deterministic challenge issuance instant shared by the
// step-up scenario tests (2023-11-14T22:13:20Z).
var fixedBase = time.Unix(1_700_000_000, 0).UTC()

const (
	acrLoa1     = "urn:example:acr:loa1"
	acrLoa2     = "urn:example:acr:loa2"
	acrLoa3     = "urn:example:acr:loa3"
	sessionUser = "user-42"
)

// paymentPolicy is the high-sensitivity interface policy: three ordered ACR
// levels, floor at loa2, and a 300 second authentication age window.
func paymentPolicy(t *testing.T) stepup.Policy {
	t.Helper()
	policy, err := stepup.NewPolicy(
		[]string{acrLoa1, acrLoa2, acrLoa3},
		acrLoa2,
		300*time.Second,
	)
	if err != nil {
		t.Fatalf("stepup.NewPolicy returned unexpected error: %v", err)
	}
	return policy
}

func mustPolicy(t *testing.T, levels []string, minACR string, maxAge time.Duration) stepup.Policy {
	t.Helper()
	policy, err := stepup.NewPolicy(levels, minACR, maxAge)
	if err != nil {
		t.Fatalf("stepup.NewPolicy(%v, %q, %s): %v", levels, minACR, maxAge, err)
	}
	return policy
}

func hasReason(reasons []stepup.FailureReason, wanted stepup.FailureReason) bool {
	for _, reason := range reasons {
		if reason == wanted {
			return true
		}
	}
	return false
}

// fakeClock is a mutable, concurrency-safe clock for deterministic tests.
type fakeClock struct {
	mu  sync.Mutex
	now time.Time
}

func newFakeClock(at time.Time) *fakeClock {
	return &fakeClock{now: at}
}

func (c *fakeClock) current() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

func (c *fakeClock) advance(delta time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = c.now.Add(delta)
}
