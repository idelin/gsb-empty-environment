package resize_test

import (
	"context"
	"errors"
	"fmt"
	"sync"
	"testing"

	"prescreen.local/ps-140c8dec65/resize"
)

// TestDeferredPriorityOrdering verifies the priority queue order and that each
// release pass services the highest-priority waiter first.
func TestDeferredPriorityOrdering(t *testing.T) {
	rt := resize.NewFakeRuntime()
	m := newTestManager(1000, rt)

	registerPod(t, m, "base", makePodSpec("base", "base",
		makeContainer("base", guarReq(100, 500), resize.PolicyNotRequired)))
	registerPod(t, m, "victim", makePodSpec("victim", "victim",
		makeContainer("victim", guarReq(100, 200), resize.PolicyNotRequired)))
	registerPod(t, m, "hi", makePodSpec("hi", "hi",
		makeContainer("hi", guarReq(100, 100), resize.PolicyNotRequired)))
	registerPod(t, m, "lo", makePodSpec("lo", "lo",
		makeContainer("lo", guarReq(100, 100), resize.PolicyNotRequired)))

	hiDesired := makePodSpec("hi", "hi",
		makeContainer("hi", guarReq(100, 500), resize.PolicyNotRequired))
	loDesired := makePodSpec("lo", "lo",
		makeContainer("lo", guarReq(100, 500), resize.PolicyNotRequired))

	hiRes := submitOK(t, m, resize.ResizeRequest{PodKey: "hi", Proposed: hiDesired, Priority: 100})
	if hiRes.Phase != resize.PhaseDeferred {
		t.Fatalf("hi phase = %q want Deferred", hiRes.Phase)
	}
	loRes := submitOK(t, m, resize.ResizeRequest{PodKey: "lo", Proposed: loDesired, Priority: 10})
	if loRes.Phase != resize.PhaseDeferred {
		t.Fatalf("lo phase = %q want Deferred", loRes.Phase)
	}

	q := m.Queue()
	if len(q) != 2 || q[0].PodKey != "hi" || q[1].PodKey != "lo" {
		t.Fatalf("priority queue order = %+v, want [hi lo]", q)
	}

	report, err := m.RemovePod("base")
	if err != nil {
		t.Fatalf("RemovePod(base): %v", err)
	}
	if len(report.Woken) != 1 || report.Woken[0] != "hi" {
		t.Fatalf("first wake = %+v, want [hi]", report.Woken)
	}
	hiSnap, _ := m.Pod("hi")
	if hiSnap.Resize.Phase != resize.PhaseCompleted {
		t.Fatalf("hi phase = %q want Completed", hiSnap.Resize.Phase)
	}
	loSnap, _ := m.Pod("lo")
	if loSnap.Resize.Phase != resize.PhaseDeferred {
		t.Fatalf("lo phase = %q want Deferred", loSnap.Resize.Phase)
	}
	q = m.Queue()
	if len(q) != 1 || q[0].PodKey != "lo" {
		t.Fatalf("queue after first release = %+v want [lo]", q)
	}
	if got := m.Node().Allocated.MemoryBytes; got != 800*testMiB {
		t.Fatalf("allocated after hi wake = %d want %d", got, 800*testMiB)
	}

	report, err = m.RemovePod("victim")
	if err != nil {
		t.Fatalf("RemovePod(victim): %v", err)
	}
	if len(report.Woken) != 1 || report.Woken[0] != "lo" {
		t.Fatalf("second wake = %+v, want [lo]", report.Woken)
	}
	loSnap, _ = m.Pod("lo")
	if loSnap.Resize.Phase != resize.PhaseCompleted {
		t.Fatalf("lo phase = %q want Completed", loSnap.Resize.Phase)
	}
	if len(m.Queue()) != 0 {
		t.Fatalf("queue not empty: %+v", m.Queue())
	}
	node := m.Node()
	if got := node.Allocated.MemoryBytes; got != 1000*testMiB {
		t.Fatalf("final allocated = %d want %d", got, 1000*testMiB)
	}
	if node.Free.MemoryBytes != 0 {
		t.Fatalf("final free = %d want 0", node.Free.MemoryBytes)
	}
}

// TestImmutableAndQoSGuards covers immutable drift, container-set drift and
// runtime QoS class rejection plus a legal within-class resize.
func TestImmutableAndQoSGuards(t *testing.T) {
	rt := resize.NewFakeRuntime()
	m := newTestManager(1024, rt)

	registerPod(t, m, "imm", makePodSpec("imm", "imm",
		makeContainer("app", guarReq(100, 100), resize.PolicyNotRequired)))

	imageDrift := makePodSpec("imm", "imm", resize.ContainerSpec{
		Name: "app", ContainerID: "app-cid", Image: "example/app:v2",
		Resources: guarReq(200, 200), Policy: resize.PolicyNotRequired,
	})
	res, err := m.SubmitResize(context.Background(), resize.ResizeRequest{PodKey: "imm", Proposed: imageDrift})
	if err == nil {
		t.Fatal("expected immutable field rejection")
	}
	if !errors.Is(err, resize.ErrImmutableField) {
		t.Fatalf("want ErrImmutableField: %v", err)
	}
	var ve *resize.ValidationError
	if !errors.As(err, &ve) {
		t.Fatalf("want *ValidationError: %T", err)
	}
	if res == nil || res.Phase != resize.PhaseInfeasible {
		t.Fatalf("phase = %+v want Infeasible", res)
	}
	if len(rt.Calls()) != 0 {
		t.Fatalf("rejected request must not touch runtime: %+v", rt.Calls())
	}
	immSnap, _ := m.Pod("imm")
	committed, _ := immSnap.Spec.Container("app")
	if committed.Image != "example/app:v1" {
		t.Fatalf("immutable image mutated: %q", committed.Image)
	}

	setDrift := makePodSpec("imm", "imm",
		makeContainer("app", guarReq(100, 100), resize.PolicyNotRequired),
		makeContainer("sidecar", guarReq(100, 100), resize.PolicyNotRequired),
	)
	_, err = m.SubmitResize(context.Background(), resize.ResizeRequest{PodKey: "imm", Proposed: setDrift})
	if !errors.Is(err, resize.ErrContainerSetDrift) {
		t.Fatalf("want ErrContainerSetDrift: %v", err)
	}

	burst := burstReq(100, 100)
	registerPod(t, m, "bq", makePodSpec("bq", "bq",
		makeContainer("b", burst, resize.PolicyNotRequired)))
	guaranteed := resize.ResourceRequirements{Requests: burst.Requests, Limits: burst.Requests}
	bqDesired := makePodSpec("bq", "bq",
		makeContainer("b", guaranteed, resize.PolicyNotRequired))
	_, err = m.SubmitResize(context.Background(), resize.ResizeRequest{PodKey: "bq", Proposed: bqDesired})
	if !errors.Is(err, resize.ErrQoSClassChanged) {
		t.Fatalf("want ErrQoSClassChanged: %v", err)
	}
	var qce *resize.QoSChangeError
	if !errors.As(err, &qce) || qce.From != resize.QoSBurstable || qce.To != resize.QoSGuaranteed {
		t.Fatalf("qos error = %+v", qce)
	}
	bqSnap, _ := m.Pod("bq")
	if bqSnap.QoS != resize.QoSBurstable {
		t.Fatalf("registered QoS changed: %s", bqSnap.QoS)
	}

	registerPod(t, m, "be", makePodSpec("be", "be",
		makeContainer("be", resize.ResourceRequirements{}, resize.PolicyNotRequired)))
	beDesired := makePodSpec("be", "be",
		makeContainer("be", resize.ResourceRequirements{Requests: resize.CPU(50)}, resize.PolicyNotRequired))
	_, err = m.SubmitResize(context.Background(), resize.ResizeRequest{PodKey: "be", Proposed: beDesired})
	if !errors.Is(err, resize.ErrQoSClassChanged) {
		t.Fatalf("BestEffort transition error = %v", err)
	}
	var beQCE *resize.QoSChangeError
	if !errors.As(err, &beQCE) || beQCE.From != resize.QoBestEffort || beQCE.To != resize.QoSBurstable {
		t.Fatalf("BestEffort qos error = %+v", beQCE)
	}

	registerPod(t, m, "lb", makePodSpec("lb", "lb",
		makeContainer("lb", burstReq(100, 100), resize.PolicyNotRequired)))
	lbDesired := makePodSpec("lb", "lb",
		makeContainer("lb", burstReq(200, 150), resize.PolicyNotRequired))
	lbRes := submitOK(t, m, resize.ResizeRequest{PodKey: "lb", Proposed: lbDesired})
	if lbRes.Phase != resize.PhaseCompleted {
		t.Fatalf("legal burstable resize failed: %s", lbRes.Status.Message)
	}
	lbSnap, _ := m.Pod("lb")
	if lbSnap.QoS != resize.QoSBurstable {
		t.Fatalf("QoS after legal resize = %s want Burstable", lbSnap.QoS)
	}
}

// TestScaleDownCommitAutoWakesQueue verifies that a successful scale-down
// commits freed capacity and the post-commit re-evaluation wakes a deferred
// scale-up in the same admission lane.
func TestScaleDownCommitAutoWakesQueue(t *testing.T) {
	rt := resize.NewFakeRuntime()
	m := newTestManager(1000, rt)

	registerPod(t, m, "shrink", makePodSpec("shrink", "shrink",
		makeContainer("shrink", guarReq(100, 700), resize.PolicyNotRequired)))
	registerPod(t, m, "waiter", makePodSpec("waiter", "waiter",
		makeContainer("waiter", guarReq(100, 100), resize.PolicyNotRequired)))

	waiterDesired := makePodSpec("waiter", "waiter",
		makeContainer("waiter", guarReq(100, 500), resize.PolicyNotRequired))
	wRes := submitOK(t, m, resize.ResizeRequest{PodKey: "waiter", Proposed: waiterDesired})
	if wRes.Phase != resize.PhaseDeferred {
		t.Fatalf("waiter phase = %q want Deferred", wRes.Phase)
	}

	shrinkDesired := makePodSpec("shrink", "shrink",
		makeContainer("shrink", guarReq(100, 200), resize.PolicyNotRequired))
	sRes := submitOK(t, m, resize.ResizeRequest{PodKey: "shrink", Proposed: shrinkDesired})
	if sRes.Phase != resize.PhaseCompleted {
		t.Fatalf("shrink phase = %q: %s", sRes.Phase, sRes.Status.Message)
	}
	if len(sRes.Woken) != 1 || sRes.Woken[0] != "waiter" {
		t.Fatalf("scale-down result woken = %+v want [waiter]", sRes.Woken)
	}

	waiterSnap, _ := m.Pod("waiter")
	if waiterSnap.Resize.Phase != resize.PhaseCompleted {
		t.Fatalf("waiter not auto-woken: %+v", waiterSnap.Resize)
	}
	node := m.Node()
	if got := node.Allocated.MemoryBytes; got != (200+500)*testMiB {
		t.Fatalf("node allocated = %d want 700Mi", got)
	}
	if len(m.Queue()) != 0 {
		t.Fatalf("queue not empty: %+v", m.Queue())
	}
}

// TestConcurrentSubmissionsAreSafe runs many concurrent distinct-pod resizes
// with concurrent readers; under -race it validates locking and exact accounting.
func TestConcurrentSubmissionsAreSafe(t *testing.T) {
	rt := resize.NewFakeRuntime()
	m := newTestManager(4096, rt)
	const n = 20
	for i := 0; i < n; i++ {
		name := fmt.Sprintf("p%02d", i)
		registerPod(t, m, name, makePodSpec(name, name,
			makeContainer(name, guarReq(100, 10), resize.PolicyNotRequired)))
	}

	var wg sync.WaitGroup
	errCh := make(chan error, n)
	for i := 0; i < n; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			name := fmt.Sprintf("p%02d", i)
			go func() {
				_ = m.Node()
				_ = m.Queue()
				_, _ = m.Pod(name)
				_ = m.Events()
			}()
			desired := makePodSpec(name, name,
				makeContainer(name, guarReq(100, 20), resize.PolicyNotRequired))
			_, err := m.SubmitResize(context.Background(), resize.ResizeRequest{PodKey: name, Proposed: desired})
			if err != nil {
				errCh <- err
			}
		}(i)
	}
	wg.Wait()
	close(errCh)
	for err := range errCh {
		t.Errorf("concurrent submit error: %v", err)
	}

	if got := m.Node().Allocated.MemoryBytes; got != n*20*testMiB {
		t.Fatalf("final allocated = %d want %d", got, n*20*testMiB)
	}
	for i := 0; i < n; i++ {
		name := fmt.Sprintf("p%02d", i)
		cur, ok := rt.CurrentResources(name + "-cid")
		if !ok || cur.Limits.MemoryBytes != 20*testMiB {
			t.Fatalf("runtime %s = %+v ok=%v", name, cur, ok)
		}
		snap, ok := m.Pod(name)
		if !ok || snap.Resize == nil || snap.Resize.Phase != resize.PhaseCompleted {
			t.Fatalf("pod %s snapshot = %+v", name, snap.Resize)
		}
	}
}

// TestPodNotFoundAndActiveGuard covers basic coordinator error paths.
func TestPodNotFoundAndActiveGuard(t *testing.T) {
	m := newTestManager(1024, nil)
	_, err := m.SubmitResize(context.Background(), resize.ResizeRequest{
		PodKey: "ghost",
		Proposed: makePodSpec("ghost", "ghost",
			makeContainer("g", guarReq(10, 10), resize.PolicyNotRequired)),
	})
	if !errors.Is(err, resize.ErrPodNotFound) {
		t.Fatalf("want ErrPodNotFound: %v", err)
	}
	if _, err := m.RemovePod("ghost"); !errors.Is(err, resize.ErrPodNotFound) {
		t.Fatalf("RemovePod ghost = %v", err)
	}

	rt := resize.NewFakeRuntime()
	m2 := newTestManager(32, rt) // 60Mi target exceeds 32Mi capacity -> deferral
	registerPod(t, m2, "busy", makePodSpec("busy", "busy",
		makeContainer("busy", guarReq(100, 10), resize.PolicyNotRequired)))
	big := makePodSpec("busy", "busy",
		makeContainer("busy", guarReq(100, 60), resize.PolicyNotRequired))
	first := submitOK(t, m2, resize.ResizeRequest{PodKey: "busy", Proposed: big})
	if first.Phase != resize.PhaseDeferred {
		t.Fatalf("setup phase = %q want Deferred", first.Phase)
	}
	_, err = m2.SubmitResize(context.Background(), resize.ResizeRequest{PodKey: "busy", Proposed: big})
	if !errors.Is(err, resize.ErrPodResizeActive) {
		t.Fatalf("second resize must hit active guard: %v", err)
	}
}

// TestFSMTransitionTableAndQoS validates the explicit state machine table and
// QoS derivation.
func TestFSMTransitionTableAndQoS(t *testing.T) {
	legal := map[resize.ResizePhase][]resize.ResizePhase{
		"":                     {resize.PhaseProposed},
		resize.PhaseProposed:   {resize.PhaseDeferred, resize.PhaseInProgress, resize.PhaseInfeasible},
		resize.PhaseDeferred:   {resize.PhaseDeferred, resize.PhaseInProgress, resize.PhaseInfeasible},
		resize.PhaseInProgress: {resize.PhaseCompleted, resize.PhaseRolledBack, resize.PhaseInfeasible},
	}
	for from, tos := range legal {
		for _, to := range tos {
			if !resize.CanTransition(from, to) {
				t.Errorf("expected legal transition %q -> %q", from, to)
			}
		}
	}
	illegal := [][2]resize.ResizePhase{
		{resize.PhaseCompleted, resize.PhaseInProgress},
		{resize.PhaseRolledBack, resize.PhaseProposed},
		{resize.PhaseInfeasible, resize.PhaseInProgress},
		{resize.PhaseProposed, resize.PhaseCompleted},
	}
	for _, tr := range illegal {
		if resize.CanTransition(tr[0], tr[1]) {
			t.Errorf("expected illegal transition %q -> %q", tr[0], tr[1])
		}
	}

	if got := resize.QoSOf([]resize.ResourceRequirements{guarReq(100, 100)}); got != resize.QoSGuaranteed {
		t.Fatalf("QoS = %s want Guaranteed", got)
	}
	if got := resize.QoSOf([]resize.ResourceRequirements{{}}); got != resize.QoBestEffort {
		t.Fatalf("QoS = %s want BestEffort", got)
	}
	if got := resize.QoSOf([]resize.ResourceRequirements{burstReq(100, 100)}); got != resize.QoSBurstable {
		t.Fatalf("QoS = %s want Burstable", got)
	}
	mixed := []resize.ResourceRequirements{guarReq(100, 100), {}}
	if got := resize.QoSOf(mixed); got != resize.QoSBurstable {
		t.Fatalf("mixed QoS = %s want Burstable", got)
	}
}

// TestPriorityQueueOrdering checks the heap ordering primitive directly.
func TestPriorityQueueOrdering(t *testing.T) {
	q := resize.NewPriorityQueue()
	q.PushItem(&resize.DeferredItem{Request: resize.ResizeRequest{PodKey: "low"}, Priority: 1, Seq: 2})
	q.PushItem(&resize.DeferredItem{Request: resize.ResizeRequest{PodKey: "high"}, Priority: 10, Seq: 1})
	q.PushItem(&resize.DeferredItem{Request: resize.ResizeRequest{PodKey: "mid"}, Priority: 5, Seq: 3})
	q.PushItem(&resize.DeferredItem{Request: resize.ResizeRequest{PodKey: "tie-old"}, Priority: 10, Seq: 4})
	q.PushItem(&resize.DeferredItem{Request: resize.ResizeRequest{PodKey: "tie-new"}, Priority: 10, Seq: 5})

	want := []string{"high", "tie-old", "tie-new", "mid", "low"}
	for i, wantKey := range want {
		item := q.PopItem()
		if item == nil || item.Request.PodKey != wantKey {
			t.Fatalf("pop %d = %+v, want %s", i, item, wantKey)
		}
	}
	if q.Len() != 0 {
		t.Fatalf("queue len = %d want 0", q.Len())
	}
}

// TestNotifyResourcesReleasedReevaluate verifies the explicit release hook
// keeps a still-oversold request queued and wakes it once capacity is freed.
func TestNotifyResourcesReleasedReevaluate(t *testing.T) {
	rt := resize.NewFakeRuntime()
	m := newTestManager(1024, rt)
	registerPod(t, m, "holder", makePodSpec("holder", "holder",
		makeContainer("holder", guarReq(100, 900), resize.PolicyNotRequired)))
	registerPod(t, m, "waiter", makePodSpec("waiter", "waiter",
		makeContainer("waiter", guarReq(100, 50), resize.PolicyNotRequired)))
	// allocated 950Mi, free 74Mi; waiter wants 500Mi -> deferred.
	desired := makePodSpec("waiter", "waiter",
		makeContainer("waiter", guarReq(100, 500), resize.PolicyNotRequired))
	res := submitOK(t, m, resize.ResizeRequest{PodKey: "waiter", Proposed: desired})
	if res.Phase != resize.PhaseDeferred {
		t.Fatalf("phase = %q want Deferred", res.Phase)
	}
	report, err := m.NotifyResourcesReleased(context.Background(), "tick")
	if err != nil {
		t.Fatal(err)
	}
	if report.StillQueued != 1 || len(report.Woken) != 0 {
		t.Fatalf("report = %+v want still queued", report)
	}
	// External capacity headroom arrives (node capacity update); the explicit
	// release notification drives the priority re-evaluation and wakes waiter.
	m.UpdateNodeCapacity(resize.Resources{CPUMillis: 100_000, MemoryBytes: 1500 * testMiB})
	report, err = m.NotifyResourcesReleased(context.Background(), "capacity-updated")
	if err != nil {
		t.Fatal(err)
	}
	if len(report.Woken) != 1 || report.Woken[0] != "waiter" {
		t.Fatalf("report = %+v want waiter woken", report)
	}
	waiterSnap, _ := m.Pod("waiter")
	if waiterSnap.Resize.Phase != resize.PhaseCompleted {
		t.Fatalf("waiter phase = %q want Completed", waiterSnap.Resize.Phase)
	}
}
