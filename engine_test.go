package zero3

import (
	"errors"
	"testing"
)

func TestTiedWeightActiveReferenceProtection(t *testing.T) {
	e, err := New(Config{PrefetchBucketSize: 8})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := e.RegisterParameter("embed", 4); err != nil {
		t.Fatal(err)
	}
	if _, err := e.RegisterParameter("other", 2); err != nil {
		t.Fatal(err)
	}
	if _, err := e.RegisterLayer("l0", "embed"); err != nil {
		t.Fatal(err)
	}
	if _, err := e.RegisterLayer("l1", "other", "embed"); err != nil {
		t.Fatal(err)
	}

	if err := e.PreHook(0); err != nil {
		t.Fatal(err)
	}
	embed, _ := e.Param("embed")
	if embed.State != AVAILABLE || embed.ActiveSubModuleCount != 1 {
		t.Fatalf("embed after pre-hook: state=%s refs=%d", embed.State, embed.ActiveSubModuleCount)
	}
	if embed.PrefetchRefCount != 1 {
		t.Fatalf("tied weight was not reserved across the prefetch window")
	}

	if err := e.PreHook(1); err != nil {
		t.Fatal(err)
	}
	if embed.ActiveSubModuleCount != 2 {
		t.Fatalf("tied active count: got %d want 2", embed.ActiveSubModuleCount)
	}

	// The first module finishes while the second is still active.  The tied
	// weight must remain resident.
	if err := e.PostHook(0); err != nil {
		t.Fatal(err)
	}
	if embed.State != AVAILABLE {
		t.Fatalf("tied weight released early: %s", embed.State)
	}
	if embed.ActiveSubModuleCount != 1 {
		t.Fatalf("tied active count after one post-hook: got %d want 1", embed.ActiveSubModuleCount)
	}
	if err := e.PostHook(1); err != nil {
		t.Fatal(err)
	}
	if embed.State != NOT_AVAILABLE {
		t.Fatalf("tied weight not partitioned after last use: %s", embed.State)
	}
	if e.LiveParamElements() != 0 || !e.AllNotAvailable() {
		t.Fatalf("ledger not clean: elements=%d", e.LiveParamElements())
	}
	if err := e.CheckInvariants(); err != nil {
		t.Fatal(err)
	}
}

func TestPrefetchKeepsNearestParametersUnderBudget(t *testing.T) {
	e, err := New(Config{
		MaxLiveParameters:  2,
		MaxReuseDistance:   8,
		PrefetchBucketSize: 10,
	})
	if err != nil {
		t.Fatal(err)
	}
	for _, name := range []string{"a", "b", "c", "d"} {
		if _, err := e.RegisterParameter(name, 1); err != nil {
			t.Fatal(err)
		}
	}
	for i, name := range []string{"a", "b", "c", "d"} {
		if _, err := e.RegisterLayer(string(rune('0'+i)), name); err != nil {
			t.Fatal(err)
		}
	}

	if err := e.PreHook(0); err != nil {
		t.Fatal(err)
	}
	states := map[string]ParamState{}
	for _, name := range []string{"a", "b", "c", "d"} {
		p, _ := e.Param(name)
		states[name] = p.State
	}
	if states["a"] != AVAILABLE || states["b"] != INFLIGHT {
		t.Fatalf("nearest prefetch not retained: %#v", states)
	}
	if states["c"] != NOT_AVAILABLE || states["d"] != NOT_AVAILABLE {
		t.Fatalf("budget exceeded by far prefetch: %#v", states)
	}
	if e.LiveParamElements() != 2 {
		t.Fatalf("live elements: got %d want 2", e.LiveParamElements())
	}
	if err := e.CheckInvariants(); err != nil {
		t.Fatal(err)
	}
}

func TestEvictionChoosesHighestReuseDistance(t *testing.T) {
	e, err := New(Config{
		MaxLiveParameters:  2,
		MaxReuseDistance:   8,
		PrefetchBucketSize: 1,
	})
	if err != nil {
		t.Fatal(err)
	}
	for _, name := range []string{"a", "b", "c", "d"} {
		if _, err := e.RegisterParameter(name, 1); err != nil {
			t.Fatal(err)
		}
	}
	e.AddLayer("l0", "a")
	e.AddLayer("l1", "b")
	e.AddLayer("l2", "c")
	e.AddLayer("l3", "d")

	if err := e.PreHook(0); err != nil {
		t.Fatal(err)
	}
	if err := e.PostHook(0); err != nil {
		t.Fatal(err)
	}
	e.WaitGather()
	if err := e.PreHook("d"); err != nil {
		t.Fatal(err)
	}
	if err := e.PostHook("d"); err != nil {
		t.Fatal(err)
	}

	// b (distance 1) and d (distance 3) are idle and resident.  Gathering c
	// must evict d, the more distant reuse, rather than b.
	if err := e.PreHook("c"); err != nil {
		t.Fatal(err)
	}
	b, _ := e.Param("b")
	d, _ := e.Param("d")
	c, _ := e.Param("c")
	if d.State != NOT_AVAILABLE || d.EvictionCount != 1 {
		t.Fatalf("d not evicted: state=%s evictions=%d", d.State, d.EvictionCount)
	}
	if b.State != AVAILABLE || c.State != AVAILABLE {
		t.Fatalf("expected b,c resident, got b=%s c=%s", b.State, c.State)
	}
	if e.LiveParamElements() != 2 {
		t.Fatalf("live elements: got %d", e.LiveParamElements())
	}
}

func TestRollbackClearsLifecycleAndBuckets(t *testing.T) {
	e, err := New(Config{PrefetchBucketSize: 4})
	if err != nil {
		t.Fatal(err)
	}
	e.AddParameter("a", 3)
	e.AddLayer("l0", "a")

	err = e.RunStep(func() error {
		if err := e.PreHook(0); err != nil {
			return err
		}
		if err := e.AddGradient("a", []float64{1, 2, 3}); err != nil {
			return err
		}
		return errors.New("boom")
	})
	if err == nil {
		t.Fatal("expected step error")
	}
	if !e.AllNotAvailable() || e.LiveParamElements() != 0 {
		t.Fatalf("rollback left live state")
	}
	if e.Gradients().HasPending() {
		t.Fatal("rollback left pending gradients")
	}
	if err := e.CheckInvariants(); err != nil {
		t.Fatal(err)
	}
}

func TestZeroSizedParameterLedger(t *testing.T) {
	e, err := New(Config{})
	if err != nil {
		t.Fatal(err)
	}
	e.AddParameter("empty", 0)
	e.AddLayer("l0", "empty")
	if err := e.PreHook(0); err != nil {
		t.Fatal(err)
	}
	if e.LiveParamElements() != 0 || e.LiveParameters() != 1 {
		t.Fatalf("zero-sized ledger: elements=%d params=%d", e.LiveParamElements(), e.LiveParameters())
	}
	if err := e.PostHook(0); err != nil {
		t.Fatal(err)
	}
	if e.LiveParameters() != 0 {
		t.Fatalf("zero-sized parameter did not partition")
	}
	if err := e.CheckInvariants(); err != nil {
		t.Fatal(err)
	}
}
