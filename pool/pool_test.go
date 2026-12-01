package pool_test

import (
	"errors"
	"fmt"
	"reflect"
	"strings"
	"testing"
	"time"

	"prescreen.local/ps-0c15a1d3e8/pool"
)

// TestBurstZeroOverProvisioning verifies that a simultaneous burst is packed
// onto the minimum number of cold-start instances via coalescing: the first
// request of each instance triggers the cold start, every later request
// fills its remaining concurrency slots instead of spawning a new instance.
func TestBurstZeroOverProvisioning(t *testing.T) {
	cfg := pool.Config{
		FunctionID:        "burst-zero-overprovision",
		MaxConcurrency:    4,
		MinInstances:      0,
		MaxInstances:      64,
		WarmPoolSize:      0,
		ColdStartDuration: 100 * time.Millisecond,
		ScaleDownCooldown: time.Second,
		PeakWindow:        10 * time.Second,
	}
	sim := newSimulator(t, cfg, constantService(500*time.Millisecond))

	const requestCount = 10
	assignments := sim.submitBurst("b", requestCount)

	snap := sim.snapshot()
	wantInstances := (requestCount + cfg.MaxConcurrency - 1) / cfg.MaxConcurrency

	if got := snap.Stats.ColdStarts; got != wantInstances {
		t.Fatalf("cold starts=%d want %d (thundering herd: one per request?)", got, wantInstances)
	}
	if got := snap.Stats.CoalescedRequests; got != requestCount-wantInstances {
		t.Fatalf("coalesced requests=%d want %d", got, requestCount-wantInstances)
	}
	if len(snap.Instances) != wantInstances {
		t.Fatalf("live instances=%d want %d", len(snap.Instances), wantInstances)
	}
	for _, in := range snap.Instances {
		if in.State != pool.StateStarting {
			t.Fatalf("instance %s state=%q want starting", in.ID, in.State)
		}
		if in.Load > cfg.MaxConcurrency {
			t.Fatalf("instance %s load=%d exceeds MaxConcurrency=%d", in.ID, in.Load, cfg.MaxConcurrency)
		}
	}

	var cold, coalesced int
	for _, a := range assignments {
		switch a.Placement {
		case pool.PlacementColdStart:
			cold++
		case pool.PlacementCoalesced:
			coalesced++
		default:
			t.Fatalf("request %s placement=%q want cold_start/coalesced", a.RequestID, a.Placement)
		}
	}
	if cold != wantInstances || coalesced != requestCount-wantInstances {
		t.Fatalf("placement breakdown cold=%d coalesced=%d; want cold=%d coalesced=%d",
			cold, coalesced, wantInstances, requestCount-wantInstances)
	}

	// The deterministic runtime drains every request.
	sim.runFor(5 * time.Second)
	if !sim.allCompleted() {
		snap := sim.snapshot()
		t.Fatalf("completion conservation failed: submitted=%d completed=%d queue=%d",
			len(sim.allIDs), snap.Stats.RequestsCompleted, snap.QueueLength)
	}
	if sim.maxLive != wantInstances {
		t.Fatalf("peak live instances=%d want %d", sim.maxLive, wantInstances)
	}
}

// TestDrainingReuse verifies that a Draining instance is excluded from normal
// routing, is reclaimed only at zero load, and can safely revert to Active
// when a spike arrives before reclamation.
func TestDrainingReuse(t *testing.T) {
	cfg := pool.Config{
		FunctionID:        "draining-reuse",
		MaxConcurrency:    4,
		MinInstances:      0,
		MaxInstances:      10,
		WarmPoolSize:      0,
		ColdStartDuration: 100 * time.Millisecond,
		ScaleDownCooldown: time.Second,
		PeakWindow:        2 * time.Second,
	}
	sim := newSimulator(t, cfg, constantService(500*time.Millisecond))
	fid := cfg.FunctionID

	// One burst fills a single cold-start instance; all requests finish.
	sim.submitBurst("b", 4)
	sim.runFor(2 * time.Second)
	if snap := sim.snapshot(); len(snap.Instances) != 1 || snap.Instances[0].State != pool.StateActive {
		t.Fatalf("workload phase snapshot=%+v", snap.Instances)
	}

	// After the sliding window ages out and the cooldown passes, the idle
	// instance is marked Draining.
	sim.jump(sim.now().Add(2 * time.Second)) // t=4s
	snap := sim.snapshot()
	if len(snap.Instances) != 1 || snap.Instances[0].State != pool.StateDraining {
		t.Fatalf("expected one Draining instance at t=4s, got %+v", snap.Instances)
	}
	if snap.Stats.DrainMarked != 1 {
		t.Fatalf("DrainMarked=%d want 1", snap.Stats.DrainMarked)
	}

	// Spike lands while the instance is Draining: it must revert to Active and
	// absorb the traffic without creating a new instance.
	first := sim.submit("spike-1")
	if first.Placement != pool.PlacementDrainingReuse {
		t.Fatalf("spike-1 placement=%q want draining_reuse", first.Placement)
	}
	second := sim.submit("spike-2")
	if second.Placement != pool.PlacementActive {
		t.Fatalf("spike-2 placement=%q want active", second.Placement)
	}
	snap = sim.snapshot()
	if len(snap.Instances) != 1 {
		t.Fatalf("spike should reuse the Draining instance, live instances=%d", len(snap.Instances))
	}
	reused := snap.Instances[0]
	if reused.State != pool.StateActive || reused.Load != 2 {
		t.Fatalf("reused instance state=%q load=%d want active/2", reused.State, reused.Load)
	}
	if snap.Stats.DrainingReused != 1 || snap.Stats.ColdStarts != 1 {
		t.Fatalf("DrainingReused=%d ColdStarts=%d want 1/1", snap.Stats.DrainingReused, snap.Stats.ColdStarts)
	}

	// Finish the spike; the next scale-down wave drains again and the following
	// tick reclaims the now-idle instance.
	if err := sim.mgr.Complete(fid, "spike-1"); err != nil {
		t.Fatal(err)
	}
	if err := sim.mgr.Complete(fid, "spike-2"); err != nil {
		t.Fatal(err)
	}
	sim.advance(4 * time.Second) // t=8s: a new drain wave marks the instance
	snap = sim.snapshot()
	if len(snap.Instances) != 1 || snap.Instances[0].State != pool.StateDraining {
		t.Fatalf("expected re-drained instance at t=8s, got %+v", snap.Instances)
	}
	sim.tick() // zero-load Draining is reclaimed
	snap = sim.snapshot()
	if len(snap.Instances) != 0 {
		t.Fatalf("expected pool reclaimed to empty, got %+v", snap.Instances)
	}
	if snap.Stats.InstancesReclaimed != 1 {
		t.Fatalf("InstancesReclaimed=%d want 1", snap.Stats.InstancesReclaimed)
	}
	if !sim.allCompleted() {
		t.Fatal("all initial and spike requests must complete")
	}
}

// TestQuotaCapEnforced verifies the hard MaxInstances bound under a burst
// larger than total capacity: exactly MaxInstances are created, excess
// requests queue FIFO and are admitted as slots free, and every request
// eventually completes while the live count never exceeds the cap.
func TestQuotaCapEnforced(t *testing.T) {
	cfg := pool.Config{
		FunctionID:        "quota-cap",
		MaxConcurrency:    4,
		MinInstances:      0,
		MaxInstances:      2,
		WarmPoolSize:      0,
		ColdStartDuration: 50 * time.Millisecond,
		ScaleDownCooldown: time.Second,
		PeakWindow:        time.Second,
	}
	sim := newSimulator(t, cfg, constantService(200*time.Millisecond))

	const requestCount = 20
	assignments := sim.submitBurst("q", requestCount)

	snap := sim.snapshot()
	if len(snap.Instances) != cfg.MaxInstances {
		t.Fatalf("live instances=%d want hard cap %d", len(snap.Instances), cfg.MaxInstances)
	}
	if snap.Stats.ColdStarts != cfg.MaxInstances {
		t.Fatalf("cold starts=%d want %d", snap.Stats.ColdStarts, cfg.MaxInstances)
	}
	wantQueued := requestCount - cfg.MaxInstances*cfg.MaxConcurrency
	if snap.QueueLength != wantQueued {
		t.Fatalf("queue length=%d want %d", snap.QueueLength, wantQueued)
	}
	queuedAssignments := 0
	for _, a := range assignments {
		if a.Placement == pool.PlacementQueued {
			queuedAssignments++
			if a.QueuePos < 1 {
				t.Fatalf("queued request %s has invalid position %d", a.RequestID, a.QueuePos)
			}
		}
	}
	if queuedAssignments != wantQueued {
		t.Fatalf("queued assignments=%d want %d", queuedAssignments, wantQueued)
	}

	sim.runFor(10 * time.Second)

	if sim.maxLive > cfg.MaxInstances {
		t.Fatalf("live instances peaked at %d, exceeding MaxInstances=%d", sim.maxLive, cfg.MaxInstances)
	}
	snap = sim.snapshot()
	if snap.Stats.InstancesCreated != cfg.MaxInstances {
		t.Fatalf("instances created=%d want exactly %d (no cap-bypass replacement)",
			snap.Stats.InstancesCreated, cfg.MaxInstances)
	}
	if snap.Stats.RequestsCompleted != requestCount {
		t.Fatalf("completed=%d want %d (completion conservation)", snap.Stats.RequestsCompleted, requestCount)
	}
	if !sim.allCompleted() {
		t.Fatal("not every request reached Completed")
	}
	if snap.QueueLength != 0 {
		t.Fatalf("queue drained but length=%d", snap.QueueLength)
	}
}

// waveScenarioResult is the compact deterministic outcome of the multi-wave
// conservation simulation, used for both the conservation assertion and the
// replay determinism check.
type waveScenarioResult struct {
	Submitted      int
	Completed      int
	ColdStarts     int
	Coalesced      int
	WarmBorrows    int
	DrainingReuse  int
	DrainMarked    int
	Reclaimed      int
	MaxLive        int
	FinalRequest   []string
	FinalInstances []string
}

func runWaveScenario(t *testing.T) waveScenarioResult {
	t.Helper()
	cfg := pool.Config{
		FunctionID:        "conservation-waves",
		MaxConcurrency:    3,
		MinInstances:      1,
		MaxInstances:      8,
		WarmPoolSize:      1,
		ColdStartDuration: 120 * time.Millisecond,
		ScaleDownCooldown: 800 * time.Millisecond,
		PeakWindow:        time.Second,
	}
	sim := newSimulator(t, cfg, indexedService(100*time.Millisecond, 60*time.Millisecond, 7))

	waves := []struct {
		at     time.Duration
		count  int
		prefix string
	}{
		{0, 6, "w1"},
		{2 * time.Second, 10, "w2"},
		{5 * time.Second, 4, "w3"},
		{8 * time.Second, 12, "w4"},
		{12 * time.Second, 3, "w5"},
	}
	total := 0
	for _, wave := range waves {
		for i := 1; i <= wave.count; i++ {
			id := fmt.Sprintf("%s-%03d", wave.prefix, i)
			sim.scheduleArrival(simBaseTime.Add(wave.at), id)
			total++
		}
	}

	sim.runUntil(simBaseTime.Add(30 * time.Second))

	snap := sim.snapshot()
	result := waveScenarioResult{
		Submitted:     total,
		Completed:     snap.Stats.RequestsCompleted,
		ColdStarts:    snap.Stats.ColdStarts,
		Coalesced:     snap.Stats.CoalescedRequests,
		WarmBorrows:   snap.Stats.WarmBorrows,
		DrainingReuse: snap.Stats.DrainingReused,
		DrainMarked:   snap.Stats.DrainMarked,
		Reclaimed:     snap.Stats.InstancesReclaimed,
		MaxLive:       sim.maxLive,
	}
	for _, req := range snap.Requests {
		result.FinalRequest = append(result.FinalRequest, fmt.Sprintf("%s:%s", req.ID, req.State))
	}
	for _, in := range snap.Instances {
		result.FinalInstances = append(result.FinalInstances, fmt.Sprintf("%s:%s:%d", in.ID, in.State, in.Load))
	}
	return result
}

// TestRequestCompletionConservation drives a dense multi-wave deterministic
// simulation with varied service times, warm borrowing, cold coalescing and
// drain/reuse cycles, and asserts every submitted request completes exactly
// once while all invariants hold.
func TestRequestCompletionConservation(t *testing.T) {
	result := runWaveScenario(t)

	if result.Completed != result.Submitted {
		t.Fatalf("completion conservation: submitted=%d completed=%d", result.Submitted, result.Completed)
	}
	if len(result.FinalRequest) != result.Submitted {
		t.Fatalf("tracked requests=%d want %d", len(result.FinalRequest), result.Submitted)
	}
	for _, entry := range result.FinalRequest {
		if !strings.HasSuffix(entry, string(pool.RequestCompleted)) {
			t.Fatalf("request not completed: %s", entry)
		}
	}
	if result.MaxLive > 8 {
		t.Fatalf("max live instances=%d exceeds MaxInstances=8", result.MaxLive)
	}
	if result.ColdStarts == 0 {
		t.Fatal("scenario should exercise request-driven cold starts")
	}
	if result.WarmBorrows == 0 {
		t.Fatal("scenario should exercise warm-pool borrowing")
	}
	// The multi-wave script is deterministic and exercises every scaling path:
	// coalescing, warm borrows, drain marking, in-flight drain reuse and
	// reclamation all occur before the 30s horizon.
	if result.Coalesced < 1 {
		t.Fatalf("coalesced requests=%d want >= 1", result.Coalesced)
	}
	if result.DrainingReuse < 1 {
		t.Fatalf("DrainingReuse=%d want >= 1", result.DrainingReuse)
	}
	if result.DrainMarked < 1 || result.Reclaimed < 1 {
		t.Fatalf("DrainMarked=%d Reclaimed=%d want both >= 1", result.DrainMarked, result.Reclaimed)
	}
	if result.WarmBorrows < 2 {
		t.Fatalf("WarmBorrows=%d want >= 2", result.WarmBorrows)
	}
}

// TestSimulationDeterministicReplay runs the same scripted scenario twice and
// requires identical outcomes, proving the injected-clock simulation is
// deterministic.
func TestSimulationDeterministicReplay(t *testing.T) {
	first := runWaveScenario(t)
	second := runWaveScenario(t)
	if !reflect.DeepEqual(first, second) {
		t.Fatalf("nondeterministic replay:\nfirst=%+v\nsecond=%+v", first, second)
	}
}

// TestLeastLoadedRouting verifies that requests spread evenly across Active
// instances and that ties break by allocation order.
func TestLeastLoadedRouting(t *testing.T) {
	cfg := pool.Config{
		FunctionID:     "least-loaded",
		MaxConcurrency: 3,
		MinInstances:   2,
		MaxInstances:   10,
	}
	sim := newSimulator(t, cfg, nil)
	sim.submitBurst("r", 6)

	snap := sim.snapshot()
	if len(snap.Instances) != 2 {
		t.Fatalf("instances=%d want 2 resident", len(snap.Instances))
	}
	for _, in := range snap.Instances {
		if in.Load != 3 {
			t.Fatalf("instance %s load=%d want balanced 3", in.ID, in.Load)
		}
	}
	wantInstance := map[string]string{
		"r-001": "least-loaded-inst-0001",
		"r-002": "least-loaded-inst-0002",
		"r-003": "least-loaded-inst-0001",
		"r-004": "least-loaded-inst-0002",
		"r-005": "least-loaded-inst-0001",
		"r-006": "least-loaded-inst-0002",
	}
	for id, wantID := range wantInstance {
		info, ok := sim.mgr.Request(cfg.FunctionID, id)
		if !ok {
			t.Fatalf("request %s not found", id)
		}
		if info.InstanceID != wantID || info.Placement != pool.PlacementActive {
			t.Fatalf("%s routed to %s (%s), want %s/active", id, info.InstanceID, info.Placement, wantID)
		}
	}
}

// TestWarmPoolBorrowAndReplenish verifies warm-pool priority, promotion to
// Active and time-driven replenishment up to WarmPoolSize.
func TestWarmPoolBorrowAndReplenish(t *testing.T) {
	cfg := pool.Config{
		FunctionID:        "warm-pool",
		MaxConcurrency:    2,
		MinInstances:      0,
		MaxInstances:      10,
		WarmPoolSize:      2,
		ColdStartDuration: 100 * time.Millisecond,
	}
	sim := newSimulator(t, cfg, nil)
	fid := cfg.FunctionID

	if counts := sim.stateCounts(); counts[pool.StateWarm] != 2 {
		t.Fatalf("initial warm count=%d want 2", counts[pool.StateWarm])
	}

	sim.submit("r1") // borrows oldest warm instance
	sim.submit("r2") // fills the borrowed Active instance (least loaded)
	sim.submit("r3") // borrows the second warm instance
	snap := sim.snapshot()
	if snap.Stats.WarmBorrows != 2 {
		t.Fatalf("WarmBorrows=%d want 2", snap.Stats.WarmBorrows)
	}
	loads := map[string]int{}
	warmLeft := 0
	for _, in := range snap.Instances {
		switch in.State {
		case pool.StateActive:
			loads[in.ID] = in.Load
		case pool.StateWarm:
			warmLeft++
		}
	}
	if warmLeft != 0 {
		t.Fatalf("warm instances left=%d want 0", warmLeft)
	}
	if loads["warm-pool-inst-0001"] != 2 {
		t.Fatalf("borrowed inst-0001 load=%d want 2", loads["warm-pool-inst-0001"])
	}
	if loads["warm-pool-inst-0002"] != 1 {
		t.Fatalf("borrowed inst-0002 load=%d want 1", loads["warm-pool-inst-0002"])
	}

	// A tick reconciles the warm pool with two cold warm-up starts.
	sim.tick()
	snap = sim.snapshot()
	warming := 0
	for _, in := range snap.Instances {
		if in.State == pool.StateStarting && in.Load == 0 {
			warming++
		}
	}
	if warming != 2 || snap.Stats.WarmCreated != 2 {
		t.Fatalf("warm replenishment starts=%d WarmCreated=%d want 2/2", warming, snap.Stats.WarmCreated)
	}

	// After the cold-start window the replacements become Warm.
	sim.advance(100 * time.Millisecond)
	if counts := sim.stateCounts(); counts[pool.StateWarm] != 2 {
		t.Fatalf("replenished warm count=%d want 2", counts[pool.StateWarm])
	}

	// Active least-loaded routing still takes priority over the warm pool.
	next := sim.submit("r4")
	if next.Placement != pool.PlacementActive || next.InstanceID != "warm-pool-inst-0002" {
		t.Fatalf("r4 placement=%q instance=%s want active/warm-pool-inst-0002",
			next.Placement, next.InstanceID)
	}

	// Unknown function and duplicate ids are reported.
	if _, err := sim.mgr.Submit(fid, "r1"); !errors.Is(err, pool.ErrDuplicateRequest) {
		t.Fatalf("duplicate submit err=%v want ErrDuplicateRequest", err)
	}
	if err := sim.mgr.Complete("missing-function", "r1"); !errors.Is(err, pool.ErrUnknownFunction) {
		t.Fatalf("complete unknown function err=%v want ErrUnknownFunction", err)
	}
}

// TestSlidingWindowDebounce verifies that a scale-down is suppressed while
// the sliding window still contains the burst peak, even after traffic is
// gone, and fires once the peak ages out.
func TestSlidingWindowDebounce(t *testing.T) {
	cfg := pool.Config{
		FunctionID:        "window-debounce",
		MaxConcurrency:    2,
		MinInstances:      0,
		MaxInstances:      10,
		ColdStartDuration: 0,
		ScaleDownCooldown: 0,
		PeakWindow:        2 * time.Second,
	}
	sim := newSimulator(t, cfg, nil)
	sim.submitBurst("w", 4) // two instances at full concurrency
	sim.tick()              // zero cold duration: instances become Active
	for i := 1; i <= 4; i++ {
		if err := sim.mgr.Complete(cfg.FunctionID, fmt.Sprintf("w-%03d", i)); err != nil {
			t.Fatal(err)
		}
	}

	// At t=1.5s the t=0 peak sample is still inside the 2s window.
	sim.advance(1500 * time.Millisecond)
	if counts := sim.stateCounts(); counts[pool.StateActive] != 2 {
		t.Fatalf("scale-down too early while peak in window: %v", counts)
	}

	// At t=2.2s the peak has aged out: desired drops to MinInstances=0.
	sim.advance(700 * time.Millisecond)
	if counts := sim.stateCounts(); counts[pool.StateDraining] != 2 {
		t.Fatalf("expected both instances Draining after window slides, got %v", counts)
	}
}

// TestScaleDownCooldownGate verifies the cooldown window independently of the
// sliding window.
func TestScaleDownCooldownGate(t *testing.T) {
	cfg := pool.Config{
		FunctionID:        "cooldown-gate",
		MaxConcurrency:    2,
		MinInstances:      0,
		MaxInstances:      10,
		ColdStartDuration: 0,
		ScaleDownCooldown: 30 * time.Second,
		PeakWindow:        time.Second,
	}
	sim := newSimulator(t, cfg, nil)
	sim.submitBurst("c", 2)
	sim.tick()
	for i := 1; i <= 2; i++ {
		if err := sim.mgr.Complete(cfg.FunctionID, fmt.Sprintf("c-%03d", i)); err != nil {
			t.Fatal(err)
		}
	}

	// Window is clear at t=2s but the 30s cooldown blocks scale-down.
	sim.advance(2 * time.Second)
	if counts := sim.stateCounts(); counts[pool.StateActive] != 1 {
		t.Fatalf("scale-down ignored cooldown: %v", counts)
	}

	// Once the cooldown elapses the next tick drains and a further tick reclaims.
	sim.advance(29 * time.Second)
	if counts := sim.stateCounts(); counts[pool.StateDraining] != 1 {
		t.Fatalf("expected Draining after cooldown, got %v", counts)
	}
	sim.tick()
	if snap := sim.snapshot(); len(snap.Instances) != 0 {
		t.Fatalf("expected reclaimed instance, got %+v", snap.Instances)
	}
}

// TestGracefulDrainWaitsForInFlight verifies Draining instances keep serving
// in-flight requests and are reclaimed only after load reaches zero.
func TestGracefulDrainWaitsForInFlight(t *testing.T) {
	cfg := pool.Config{
		FunctionID:        "graceful-drain",
		MaxConcurrency:    2,
		MinInstances:      0,
		MaxInstances:      5,
		ColdStartDuration: 10 * time.Millisecond,
		ScaleDownCooldown: 100 * time.Millisecond,
		PeakWindow:        time.Second,
	}
	sim := newSimulator(t, cfg, nil)
	fid := cfg.FunctionID

	sim.submit("g-1")                  // cold start on the single instance
	sim.submit("g-2")                  // coalesced onto the same instance's second slot
	sim.advance(20 * time.Millisecond) // cold start ready

	// Complete only the first request; g-2 remains in flight.
	if err := sim.mgr.Complete(fid, "g-1"); err != nil {
		t.Fatal(err)
	}

	// Window ages out and cooldown passes: the instance is marked Draining
	// while still carrying g-2.
	sim.advance(3 * time.Second)
	snap := sim.snapshot()
	if len(snap.Instances) != 1 {
		t.Fatalf("instances=%d want 1", len(snap.Instances))
	}
	draining := snap.Instances[0]
	if draining.State != pool.StateDraining || draining.Load != 1 {
		t.Fatalf("instance state=%q load=%d want draining/1", draining.State, draining.Load)
	}

	// Repeated ticks must not reclaim a Draining instance with in-flight load.
	sim.advance(500 * time.Millisecond)
	sim.tick()
	sim.advance(time.Second)
	snap = sim.snapshot()
	if len(snap.Instances) != 1 || snap.Instances[0].State != pool.StateDraining || snap.Instances[0].Load != 1 {
		t.Fatalf("draining instance with in-flight request changed unexpectedly: %+v", snap.Instances)
	}

	// After the last request completes, the next tick reclaims it.
	if err := sim.mgr.Complete(fid, "g-2"); err != nil {
		t.Fatal(err)
	}
	sim.tick()
	snap = sim.snapshot()
	if len(snap.Instances) != 0 {
		t.Fatalf("instance still present after drain completed: %+v", snap.Instances)
	}
	if snap.Stats.InstancesReclaimed != 1 {
		t.Fatalf("InstancesReclaimed=%d want 1", snap.Stats.InstancesReclaimed)
	}
}

// TestMultiTenantIsolation verifies independent pools, quotas and warm pools
// for different functions sharing one Manager and clock.
func TestMultiTenantIsolation(t *testing.T) {
	clk := pool.NewFakeClock(simBaseTime)
	mgr := pool.NewManager(clk)
	cfgA := pool.Config{
		FunctionID: "fn-a", Tenant: "tenant-1", MaxConcurrency: 2,
		MinInstances: 1, MaxInstances: 3, ColdStartDuration: 10 * time.Millisecond,
	}
	cfgB := pool.Config{
		FunctionID: "fn-b", Tenant: "tenant-2", MaxConcurrency: 4,
		MinInstances: 0, MaxInstances: 2, WarmPoolSize: 1, ColdStartDuration: 10 * time.Millisecond,
	}
	if err := mgr.Register(cfgA); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Register(cfgB); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Register(cfgA); !errors.Is(err, pool.ErrFunctionAlreadyRegistered) {
		t.Fatalf("duplicate register err=%v want ErrFunctionAlreadyRegistered", err)
	}
	if _, err := mgr.Submit("fn-missing", "x"); !errors.Is(err, pool.ErrUnknownFunction) {
		t.Fatalf("unknown function err=%v want ErrUnknownFunction", err)
	}

	simA := newSimulatorWith(t, clk, mgr, cfgA.FunctionID, nil)
	simB := newSimulatorWith(t, clk, mgr, cfgB.FunctionID, nil)

	simA.submit("a-1")
	simA.submit("a-2") // fills the resident A instance
	simA.submit("a-3") // triggers A cold start
	simB.submit("b-1") // borrows B's seeded warm instance
	simB.submit("b-2") // shares the borrowed Active instance

	clk.Advance(20 * time.Millisecond)
	mgr.Tick()

	snapA, ok := mgr.Snapshot("fn-a")
	if !ok {
		t.Fatal("fn-a snapshot missing")
	}
	if len(snapA.Instances) != 2 || snapA.Stats.ColdStarts != 1 {
		t.Fatalf("fn-a after settle instances=%d cold=%d", len(snapA.Instances), snapA.Stats.ColdStarts)
	}
	snapB, ok := mgr.Snapshot("fn-b")
	if !ok {
		t.Fatal("fn-b snapshot missing")
	}
	if snapB.QueueLength != 0 || len(snapB.Instances) > cfgB.MaxInstances {
		t.Fatalf("fn-b unexpected state instances=%d queue=%d", len(snapB.Instances), snapB.QueueLength)
	}
	if snapB.Stats.WarmBorrows != 1 || snapB.Stats.WarmCreated != 1 {
		t.Fatalf("fn-b warm borrow=%d replenish=%d want 1/1", snapB.Stats.WarmBorrows, snapB.Stats.WarmCreated)
	}

	// Heavy A burst saturates A's own cap; B must stay isolated and unbothered.
	simA.submitBurst("a-heavy", 10)
	snapA, _ = mgr.Snapshot("fn-a")
	if len(snapA.Instances) > cfgA.MaxInstances {
		t.Fatalf("fn-a live=%d exceeds own MaxInstances=%d", len(snapA.Instances), cfgA.MaxInstances)
	}
	if snapA.QueueLength != 7 {
		t.Fatalf("fn-a queue=%d want 7", snapA.QueueLength)
	}
	snapB, _ = mgr.Snapshot("fn-b")
	if snapB.QueueLength != 0 || len(snapB.Instances) > cfgB.MaxInstances {
		t.Fatalf("fn-b affected by fn-a burst: instances=%d queue=%d", len(snapB.Instances), snapB.QueueLength)
	}

	fns := mgr.Functions()
	if len(fns) != 2 || fns[0] != "fn-a" || fns[1] != "fn-b" {
		t.Fatalf("Functions()=%v want [fn-a fn-b]", fns)
	}
}

// TestConfigValidation covers rejected policies and default application.
func TestConfigValidation(t *testing.T) {
	mgr := pool.NewManager(pool.NewFakeClock(simBaseTime))
	invalid := []pool.Config{
		{FunctionID: "", MaxConcurrency: 1, MaxInstances: 1},
		{FunctionID: "bad", MaxConcurrency: 0, MaxInstances: 1},
		{FunctionID: "bad", MaxConcurrency: 1, MaxInstances: 0},
		{FunctionID: "bad", MaxConcurrency: 1, MinInstances: 5, MaxInstances: 2},
		{FunctionID: "bad", MaxConcurrency: 1, MaxInstances: 1, WarmPoolSize: -1},
		{FunctionID: "bad", MaxConcurrency: 1, MaxInstances: 1, ColdStartDuration: -time.Second},
		{FunctionID: "bad", MaxConcurrency: 1, MaxInstances: 1, ScaleDownCooldown: -time.Second},
	}
	for i, cfg := range invalid {
		if err := mgr.Register(cfg); !errors.Is(err, pool.ErrInvalidConfig) {
			t.Fatalf("invalid case %d (%+v): err=%v want ErrInvalidConfig", i, cfg, err)
		}
	}
	if err := mgr.Register(pool.Config{FunctionID: "defaults", MaxConcurrency: 2, MaxInstances: 4}); err != nil {
		t.Fatalf("valid config rejected: %v", err)
	}
	snap, ok := mgr.Snapshot("defaults")
	if !ok {
		t.Fatal("defaults pool missing")
	}
	if snap.Config.PeakWindow != pool.DefaultPeakWindow {
		t.Fatalf("PeakWindow default=%v want %v", snap.Config.PeakWindow, pool.DefaultPeakWindow)
	}
}

// TestTickLifecycleEvents checks clock-driven readiness events and the next
// deadline hint.
func TestTickLifecycleEvents(t *testing.T) {
	cfg := pool.Config{
		FunctionID:        "tick-events",
		MaxConcurrency:    2,
		MaxInstances:      4,
		ColdStartDuration: 50 * time.Millisecond,
	}
	clk := pool.NewFakeClock(simBaseTime)
	mgr := pool.NewManager(clk)
	if err := mgr.Register(cfg); err != nil {
		t.Fatal(err)
	}
	assignment, err := mgr.Submit(cfg.FunctionID, "e-1")
	if err != nil {
		t.Fatal(err)
	}
	if assignment.Placement != pool.PlacementColdStart {
		t.Fatalf("placement=%q want cold_start", assignment.Placement)
	}
	if deadline := mgr.NextDeadline(); !deadline.Equal(simBaseTime.Add(50 * time.Millisecond)) {
		t.Fatalf("NextDeadline=%v want %v", deadline, simBaseTime.Add(50*time.Millisecond))
	}
	if events := mgr.Tick(); len(events) != 0 {
		t.Fatalf("tick before readiness emitted %d events: %+v", len(events), events)
	}
	clk.Advance(50 * time.Millisecond)
	events := mgr.Tick()
	ready := 0
	for _, ev := range events {
		if ev.Type == pool.EventInstanceReady && ev.InstanceID == "tick-events-inst-0001" {
			ready++
		}
	}
	if ready != 1 {
		t.Fatalf("expected one instance_ready event, got %+v", events)
	}
	if deadline := mgr.NextDeadline(); !deadline.IsZero() {
		t.Fatalf("NextDeadline=%v after readiness want zero", deadline)
	}
}
