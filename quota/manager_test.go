package quota

import (
	"fmt"
	"sync"
	"sync/atomic"
	"testing"

	"prescreen.local/ps-ce14ee4f3d/resource"
)

func simplePod(uid string, cpu resource.Quantity) *resource.Pod {
	return &resource.Pod{
		UID:       uid,
		Namespace: "ns",
		Spec: resource.PodSpec{
			Containers: []resource.Container{{
				Name: "app",
				Resources: resource.ResourceRequirements{
					Requests: resource.ResourceList{resource.CPU: cpu},
					Limits:   resource.ResourceList{resource.CPU: cpu},
				},
			}},
		},
	}
}

func TestAdmitAndExceed(t *testing.T) {
	m := NewManager()
	if err := m.AddQuota(ResourceQuota{
		Name: "cpu-quota",
		Hard: resource.ResourceList{
			resource.RequestsCPU: resource.MustParse("4"),
			"cpu":                resource.MustParse("4"),
			resource.Pods:        resource.MustParse("2"),
		},
	}); err != nil {
		t.Fatal(err)
	}

	d1, err := m.Admit(simplePod("p1", resource.MustParse("2")))
	if err != nil || !d1.Allowed {
		t.Fatalf("first admit: %+v err=%v", d1, err)
	}
	d2, err := m.Admit(simplePod("p2", resource.MustParse("2")))
	if err != nil || !d2.Allowed {
		t.Fatalf("second admit should fill quota: %+v err=%v", d2, err)
	}
	d3, err := m.Admit(simplePod("p3", resource.MustParse("100m")))
	if err != nil {
		t.Fatalf("rejection is a decision, not error: %v", err)
	}
	if d3.Allowed {
		t.Fatalf("third admit must be rejected: %+v", d3)
	}
	if m.Admitted("p3") {
		t.Fatal("rejected pod must never be recorded")
	}
	used, _ := m.Used("cpu-quota")
	if !used.Get(resource.RequestsCPU).Equal(resource.MustParse("4")) {
		t.Errorf("used cpu = %s, want 4", used.Get(resource.RequestsCPU))
	}
	if !used.Get(resource.Pods).Equal(resource.MustParse("2")) {
		t.Errorf("used pods = %s, want 2", used.Get(resource.Pods))
	}
}

func TestDuplicateAdmitAndRelease(t *testing.T) {
	m := NewManager()
	_ = m.AddQuota(ResourceQuota{Name: "q", Hard: resource.ResourceList{
		resource.CPU: resource.MustParse("10")}})
	pod := simplePod("p1", resource.MustParse("1"))
	if _, err := m.Admit(pod); err != nil {
		t.Fatal(err)
	}
	if _, err := m.Admit(pod); err == nil {
		t.Fatal("duplicate UID must be rejected")
	}
	released, err := m.Release("p1")
	if err != nil {
		t.Fatal(err)
	}
	if _, ok := released["q"]; !ok {
		t.Fatalf("release should report quota q, got %v", released)
	}
	used, _ := m.Used("q")
	if !used.Get(resource.CPU).IsZero() {
		t.Fatalf("quota not released: %s", used.Get(resource.CPU))
	}
	if _, err := m.Release("p1"); err == nil {
		t.Fatal("double release must error to avoid leaks")
	}
	// Re-admission after release must work again.
	if d, err := m.Admit(pod); err != nil || !d.Allowed {
		t.Fatalf("re-admit after release failed: %+v %v", d, err)
	}
}

func TestAllOrNothingCrossQuota(t *testing.T) {
	m := NewManager()
	_ = m.AddQuota(ResourceQuota{Name: "room", Hard: resource.ResourceList{
		resource.CPU: resource.MustParse("100")}})
	_ = m.AddQuota(ResourceQuota{Name: "tight", Hard: resource.ResourceList{
		resource.CPU: resource.MustParse("1")}})

	// First pod fills "tight" completely.
	if d, err := m.Admit(simplePod("p1", resource.MustParse("1"))); err != nil || !d.Allowed {
		t.Fatalf("setup admit: %+v %v", d, err)
	}
	// Second pod fails on "tight"; "room" must remain untouched.
	d, err := m.Admit(simplePod("p2", resource.MustParse("2")))
	if err != nil {
		t.Fatal(err)
	}
	if d.Allowed {
		t.Fatal("expected rejection on tight quota")
	}
	roomUsed, _ := m.Used("room")
	if !roomUsed.Get(resource.CPU).Equal(resource.MustParse("1")) {
		t.Fatalf("room quota leaked partial charge: %s", roomUsed.Get(resource.CPU))
	}
	tightUsed, _ := m.Used("tight")
	if !tightUsed.Get(resource.CPU).Equal(resource.MustParse("1")) {
		t.Fatalf("tight quota changed unexpectedly: %s", tightUsed.Get(resource.CPU))
	}
}

func TestUpdateDeltaAcrossScopes(t *testing.T) {
	m := NewManager()
	_ = m.AddQuota(ResourceQuota{
		Name:   "term",
		Hard:   resource.ResourceList{resource.CPU: resource.MustParse("10")},
		Scopes: []string{ScopeTerminating},
	})
	_ = m.AddQuota(ResourceQuota{
		Name:   "nonterm",
		Hard:   resource.ResourceList{resource.CPU: resource.MustParse("10")},
		Scopes: []string{ScopeNotTerminating},
	})

	pod := simplePod("p1", resource.MustParse("2"))
	if d, err := m.Admit(pod); err != nil || !d.Allowed {
		t.Fatalf("admit: %+v %v", d, err)
	}
	nonterm, _ := m.Used("nonterm")
	term, _ := m.Used("term")
	if !nonterm.Get(resource.CPU).Equal(resource.MustParse("2")) || !term.Get(resource.CPU).IsZero() {
		t.Fatalf("scope routing wrong: nonterm=%s term=%s", nonterm.Get(resource.CPU), term.Get(resource.CPU))
	}

	// Grow within the same scope.
	pod.Spec.Containers[0].Resources.Requests[resource.CPU] = resource.MustParse("4")
	pod.Spec.Containers[0].Resources.Limits[resource.CPU] = resource.MustParse("4")
	if d, err := m.Update(pod); err != nil || !d.Allowed {
		t.Fatalf("grow update: %+v %v", d, err)
	}
	nonterm, _ = m.Used("nonterm")
	if !nonterm.Get(resource.CPU).Equal(resource.MustParse("4")) {
		t.Fatalf("delta grow wrong: %s", nonterm.Get(resource.CPU))
	}

	// Flip scope: charge must move atomically from nonterm to term.
	pod.Spec.ActiveDeadlineSeconds = ads(60)
	if d, err := m.Update(pod); err != nil || !d.Allowed {
		t.Fatalf("scope flip update: %+v %v", d, err)
	}
	nonterm, _ = m.Used("nonterm")
	term, _ = m.Used("term")
	if !nonterm.Get(resource.CPU).IsZero() || !term.Get(resource.CPU).Equal(resource.MustParse("4")) {
		t.Fatalf("scope migration wrong: nonterm=%s term=%s",
			nonterm.Get(resource.CPU), term.Get(resource.CPU))
	}

	// An update that would overflow the destination quota must be rolled back.
	pod.Spec.Containers[0].Resources.Requests[resource.CPU] = resource.MustParse("11")
	pod.Spec.Containers[0].Resources.Limits[resource.CPU] = resource.MustParse("11")
	if d, err := m.Update(pod); err != nil || d.Allowed {
		t.Fatalf("oversized update must be rejected atomically: %+v %v", d, err)
	}
	term, _ = m.Used("term")
	if !term.Get(resource.CPU).Equal(resource.MustParse("4")) {
		t.Fatalf("rejected update mutated ledger: %s", term.Get(resource.CPU))
	}

	if !m.LedgerConsistent() {
		t.Fatal("ledger inconsistent after updates")
	}
}

func TestDeleteQuotaProtection(t *testing.T) {
	m := NewManager()
	if err := m.AddQuota(ResourceQuota{Name: "q", Hard: resource.ResourceList{
		resource.CPU: resource.MustParse("10")}}); err != nil {
		t.Fatal(err)
	}
	if err := m.AddQuota(ResourceQuota{Name: "q", Hard: resource.ResourceList{
		resource.CPU: resource.MustParse("20")}}); err == nil {
		t.Fatal("re-registering an existing quota must fail")
	}
	if _, err := m.Admit(simplePod("p1", resource.MustParse("1"))); err != nil {
		t.Fatal(err)
	}
	if err := m.DeleteQuota("q"); err == nil {
		t.Fatal("deleting a quota with live charges must fail")
	}
	if _, err := m.Release("p1"); err != nil {
		t.Fatal(err)
	}
	if err := m.DeleteQuota("q"); err != nil {
		t.Fatalf("delete after release should succeed: %v", err)
	}
}

func TestInitPeakChargedToQuota(t *testing.T) {
	m := NewManager()
	_ = m.AddQuota(ResourceQuota{Name: "q", Hard: resource.ResourceList{
		resource.CPU: resource.MustParse("3")}})
	pod := &resource.Pod{UID: "p1", Spec: resource.PodSpec{
		Containers: []resource.Container{{
			Name:      "app",
			Resources: resource.ResourceRequirements{Requests: resource.ResourceList{resource.CPU: resource.MustParse("500m")}},
		}},
		InitContainers: []resource.Container{{
			Name:      "init",
			Resources: resource.ResourceRequirements{Requests: resource.ResourceList{resource.CPU: resource.MustParse("4")}},
		}},
	}}
	d, err := m.Admit(pod)
	if err != nil {
		t.Fatal(err)
	}
	if d.Allowed {
		t.Fatal("init peak of 4 cpu against hard 3 must be rejected")
	}
}

// TestConcurrentNoOversell is the high-concurrency race stress test. Run it
// with: go test -race ./...
func TestConcurrentNoOversell(t *testing.T) {
	m := NewManager()
	const hardCPU = 16
	_ = m.AddQuota(ResourceQuota{
		Name: "q",
		Hard: resource.ResourceList{
			resource.CPU:  resource.MustParse(fmt.Sprint(hardCPU)),
			resource.Pods: resource.MustParse("50"),
		},
	})

	const goroutines = 64
	const iterations = 200
	var admitted int64
	var rejected int64
	var wg sync.WaitGroup

	for g := 0; g < goroutines; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			// Deterministic per-goroutine LCG, no shared rand source.
			seed := uint64(g*7919 + 1)
			next := func() uint64 {
				seed = seed*6364136223846793005 + 1442695040888963407
				return seed
			}
			for i := 0; i < iterations; i++ {
				uid := fmt.Sprintf("g%d-%d", g, i)
				cpu := resource.FromInt(int64(1 + next()%4)) // 1..4 cpu
				pod := simplePod(uid, cpu)
				d, err := m.Admit(pod)
				if err != nil {
					t.Errorf("unexpected admit error: %v", err)
					return
				}
				if d.Allowed {
					atomic.AddInt64(&admitted, 1)
					// Mix releases with long-lived pods so the hard limit is
					// exercised repeatedly without leaking reservations.
					if next()%3 == 0 {
						if _, err := m.Release(uid); err != nil {
							t.Errorf("release error: %v", err)
							return
						}
					}
				} else {
					atomic.AddInt64(&rejected, 1)
				}
			}
		}(g)
	}
	wg.Wait()

	if admitted == 0 || rejected == 0 {
		t.Fatalf("stress test should see both outcomes: admitted=%d rejected=%d",
			admitted, rejected)
	}
	used, err := m.Used("q")
	if err != nil {
		t.Fatal(err)
	}
	cpuUsed := used.Get(resource.CPU)
	if cpuUsed.Cmp(resource.MustParse(fmt.Sprint(hardCPU))) > 0 {
		t.Fatalf("OVERSELL: used cpu %s > hard %d", cpuUsed, hardCPU)
	}
	if pods := used.Get(resource.Pods); pods.Cmp(resource.MustParse("50")) > 0 {
		t.Fatalf("OVERSELL: used pods %s > hard 50", pods)
	}
	if !m.LedgerConsistent() {
		t.Fatal("ledger conservation broken after concurrent run")
	}

	// Release every surviving pod: all quotas must return to zero.
	var releaseWG sync.WaitGroup
	for uid := range m.podsSnapshot() {
		releaseWG.Add(1)
		go func(uid string) {
			defer releaseWG.Done()
			if _, err := m.Release(uid); err != nil {
				t.Errorf("final release error: %v", err)
			}
		}(uid)
	}
	releaseWG.Wait()
	used, _ = m.Used("q")
	if len(used) != 0 {
		t.Fatalf("quota leaked after releasing all pods: %v", used)
	}
	if !m.LedgerConsistent() {
		t.Fatal("ledger inconsistent after full release")
	}
}

// podsSnapshot is a test helper returning a copy of admitted UIDs.
func (m *Manager) podsSnapshot() map[string]struct{} {
	m.mu.Lock()
	defer m.mu.Unlock()
	out := make(map[string]struct{}, len(m.pods))
	for uid := range m.pods {
		out[uid] = struct{}{}
	}
	return out
}
