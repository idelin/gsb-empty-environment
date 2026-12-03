package resize_test

import (
	"context"
	"errors"
	"testing"

	"prescreen.local/ps-140c8dec65/resize"
)

// TestOversellInterceptionDefersAndAutoWakes verifies that a scale-up which
// would oversell the node is intercepted into the Deferred queue without
// mutating allocation/runtime state, and that releasing another pod's
// allocation automatically wakes the waiter and completes the resize.
func TestOversellInterceptionDefersAndAutoWakes(t *testing.T) {
	rt := resize.NewFakeRuntime()
	m := newTestManager(1024, rt)

	registerPod(t, m, "holder", makePodSpec("holder", "holder",
		makeContainer("holder", guarReq(100, 700), resize.PolicyNotRequired)))
	registerPod(t, m, "waiter", makePodSpec("waiter", "waiter",
		makeContainer("waiter", guarReq(100, 100), resize.PolicyNotRequired)))

	nodeBefore := m.Node()
	if got := nodeBefore.Allocated.MemoryBytes; got != 800*testMiB {
		t.Fatalf("initial allocated memory = %d, want %d", got, 800*testMiB)
	}
	if got := nodeBefore.Free.MemoryBytes; got != 224*testMiB {
		t.Fatalf("initial free memory = %d, want %d", got, 224*testMiB)
	}

	desiredWaiter := makePodSpec("waiter", "waiter",
		makeContainer("waiter", guarReq(100, 600), resize.PolicyNotRequired))
	res := submitOK(t, m, resize.ResizeRequest{PodKey: "waiter", Proposed: desiredWaiter, Priority: 0})
	if res.Phase != resize.PhaseDeferred {
		t.Fatalf("oversell resize phase = %q, want Deferred; status=%+v", res.Phase, res.Status)
	}
	if res.Status.Reason != resize.ReasonCapacity {
		t.Fatalf("deferred reason = %q, want %q", res.Status.Reason, resize.ReasonCapacity)
	}

	// The deferral must not reserve capacity or touch the runtime.
	if got := m.Node().Allocated.MemoryBytes; got != 800*testMiB {
		t.Fatalf("allocated memory changed while deferred: got %d want %d", got, 800*testMiB)
	}
	if calls := rt.CallsFor("ApplyResources", "waiter-cid"); len(calls) != 0 {
		t.Fatalf("waiter cgroup touched while deferred: %+v", calls)
	}
	if _, ok := rt.CurrentResources("waiter-cid"); ok {
		t.Fatal("waiter runtime spec should not exist before admission")
	}
	queue := m.Queue()
	if len(queue) != 1 || queue[0].PodKey != "waiter" {
		t.Fatalf("queue = %+v, want single waiter", queue)
	}
	if _, ok := findEvent(m.Events(), resize.EventResizeDeferred, "waiter"); !ok {
		t.Fatal("missing ResizeDeferred event for waiter")
	}

	// Release the holder pod: its 700Mi allocation is freed and the queue is
	// re-evaluated automatically inside RemovePod.
	report, err := m.RemovePod("holder")
	if err != nil {
		t.Fatalf("RemovePod: %v", err)
	}
	if len(report.Woken) != 1 || report.Woken[0] != "waiter" {
		t.Fatalf("wake report = %+v, want [waiter]", report)
	}
	if report.StillQueued != 0 || len(m.Queue()) != 0 {
		t.Fatalf("queue should be empty after wake: report=%+v queue=%+v", report, m.Queue())
	}

	waiterSnap, ok := m.Pod("waiter")
	if !ok {
		t.Fatal("waiter pod missing after release")
	}
	if waiterSnap.Resize == nil || waiterSnap.Resize.Phase != resize.PhaseCompleted {
		t.Fatalf("waiter resize = %+v, want Completed", waiterSnap.Resize)
	}
	if got := waiterSnap.Allocated["waiter"].MemoryBytes; got != 600*testMiB {
		t.Fatalf("waiter allocated memory = %d, want %d", got, 600*testMiB)
	}

	nodeAfter := m.Node()
	if got := nodeAfter.Allocated.MemoryBytes; got != 600*testMiB {
		t.Fatalf("node allocated after wake = %d, want %d", got, 600*testMiB)
	}
	if got := nodeAfter.Free.MemoryBytes; got != 424*testMiB {
		t.Fatalf("node free after wake = %d, want %d", got, 424*testMiB)
	}

	applied, ok := rt.CurrentResources("waiter-cid")
	if !ok {
		t.Fatal("waiter runtime resources missing after wake")
	}
	if applied.Limits.MemoryBytes != 600*testMiB || applied.Limits.CPUMillis != 100 {
		t.Fatalf("waiter cgroup spec = %+v, want cpu=100 mem=600Mi", applied)
	}
	if calls := rt.CallsFor("ApplyResources", "waiter-cid"); len(calls) != 1 {
		t.Fatalf("waiter ApplyResources calls = %d, want 1", len(calls))
	}
	if _, ok := findEvent(m.Events(), resize.EventDeferredWake, "waiter"); !ok {
		t.Fatal("missing DeferredWake event for waiter")
	}
	if _, ok := findEvent(m.Events(), resize.EventResizeCompleted, "waiter"); !ok {
		t.Fatal("missing ResizeCompleted event for waiter")
	}
}

// TestMultiContainerCoordinatedRestartPolicy verifies the policy split:
// NotRequired containers are hot-updated via cgroup ApplyResources while all
// RestartContainer containers are executed together as one coordinated
// restart batch carrying the new spec.
func TestMultiContainerCoordinatedRestartPolicy(t *testing.T) {
	rt := resize.NewFakeRuntime()
	m := newTestManager(4096, rt)

	spec := makePodSpec("web", "web",
		makeContainer("hot", guarReq(100, 100), resize.PolicyNotRequired),
		makeContainer("restart-a", guarReq(100, 100), resize.PolicyRestartContainer),
		makeContainer("restart-b", guarReq(100, 100), resize.PolicyRestartContainer),
	)
	registerPod(t, m, "web", spec)

	desired := makePodSpec("web", "web",
		makeContainer("hot", guarReq(250, 128), resize.PolicyNotRequired),
		makeContainer("restart-a", guarReq(100, 200), resize.PolicyRestartContainer),
		makeContainer("restart-b", guarReq(100, 300), resize.PolicyRestartContainer),
	)
	res := submitOK(t, m, resize.ResizeRequest{PodKey: "web", Proposed: desired})
	if res.Phase != resize.PhaseCompleted {
		t.Fatalf("resize phase = %q want Completed: %s", res.Phase, res.Status.Message)
	}

	hotCalls := rt.CallsFor("ApplyResources", "hot-cid")
	if len(hotCalls) != 1 {
		t.Fatalf("hot ApplyResources calls = %d want 1 (%+v)", len(hotCalls), hotCalls)
	}
	if hotCalls[0].Desired.Limits.CPUMillis != 250 || hotCalls[0].Desired.Limits.MemoryBytes != 128*testMiB {
		t.Fatalf("hot applied spec = %+v", hotCalls[0].Desired)
	}
	if rt.RestartCount("hot-cid") != 0 {
		t.Fatalf("hot container must not restart, count=%d", rt.RestartCount("hot-cid"))
	}
	if cur, ok := rt.CurrentResources("hot-cid"); !ok || cur.Limits.MemoryBytes != 128*testMiB || cur.Limits.CPUMillis != 250 {
		t.Fatalf("hot runtime view = %+v ok=%v", cur, ok)
	}

	var batchOps []resize.RuntimeCall
	singularRestarts := 0
	for _, call := range rt.Calls() {
		switch call.Operation {
		case "RestartContainers":
			batchOps = append(batchOps, call)
		case "RestartContainer":
			singularRestarts++
		}
	}
	if singularRestarts != 0 {
		t.Fatalf("expected batch restart only, got %d singular RestartContainer calls", singularRestarts)
	}
	if len(batchOps) != 2 {
		t.Fatalf("batch ops = %d want 2: %+v", len(batchOps), batchOps)
	}
	batchByID := map[string]resize.RuntimeCall{}
	for _, op := range batchOps {
		batchByID[op.ContainerID] = op
	}
	for _, id := range []string{"restart-a-cid", "restart-b-cid"} {
		op, ok := batchByID[id]
		if !ok {
			t.Fatalf("batch missing %s; ops=%+v", id, batchOps)
		}
		if rt.RestartCount(id) != 1 {
			t.Fatalf("%s restart count = %d want 1", id, rt.RestartCount(id))
		}
		if op.Container == "" {
			t.Fatalf("batch op for %s missing container name", id)
		}
	}
	if batchByID["restart-a-cid"].Desired.Limits.MemoryBytes != 200*testMiB {
		t.Fatalf("restart-a batch spec = %+v", batchByID["restart-a-cid"].Desired)
	}
	if batchByID["restart-b-cid"].Desired.Limits.MemoryBytes != 300*testMiB {
		t.Fatalf("restart-b batch spec = %+v", batchByID["restart-b-cid"].Desired)
	}

	snap, ok := m.Pod("web")
	if !ok {
		t.Fatal("web pod missing")
	}
	if snap.Resize == nil || snap.Resize.Phase != resize.PhaseCompleted {
		t.Fatalf("status = %+v want Completed", snap.Resize)
	}
	if len(snap.Resize.Changes) != 3 {
		t.Fatalf("changes = %d want 3", len(snap.Resize.Changes))
	}
	changeByName := map[string]resize.ContainerChangeStatus{}
	for _, ch := range snap.Resize.Changes {
		changeByName[ch.Name] = ch
	}
	if !changeByName["hot"].Applied || changeByName["hot"].Restarted {
		t.Fatalf("hot change flags = %+v", changeByName["hot"])
	}
	if !changeByName["restart-a"].Applied || !changeByName["restart-a"].Restarted {
		t.Fatalf("restart-a change flags = %+v", changeByName["restart-a"])
	}
	if snap.Allocated["hot"].MemoryBytes != 128*testMiB ||
		snap.Allocated["restart-a"].MemoryBytes != 200*testMiB ||
		snap.Allocated["restart-b"].MemoryBytes != 300*testMiB {
		t.Fatalf("allocated map = %+v", snap.Allocated)
	}
	if got := m.Node().Allocated.MemoryBytes; got != (128+200+300)*testMiB {
		t.Fatalf("node allocated = %d want %d", got, (128+200+300)*testMiB)
	}

	hotSpec, _ := snap.Spec.Container("hot")
	if hotSpec.Resources.Requests.CPUMillis != 250 || hotSpec.Policy != resize.PolicyNotRequired {
		t.Fatalf("committed hot spec = %+v", hotSpec)
	}
	raSpec, _ := snap.Spec.Container("restart-a")
	if raSpec.Resources.Limits.MemoryBytes != 200*testMiB || raSpec.Policy != resize.PolicyRestartContainer {
		t.Fatalf("committed restart-a spec = %+v", raSpec)
	}
}

// TestCoordinatedRestartBatchFailureRollsBackHotUpdate proves transactional
// rollback across policy groups: a failed restart batch compensates the
// already-applied hot cgroup update and restores the atomic allocation view.
func TestCoordinatedRestartBatchFailureRollsBackHotUpdate(t *testing.T) {
	rt := resize.NewFakeRuntime()
	rt.BatchErr = errInjected
	m := newTestManager(4096, rt)

	spec := makePodSpec("web", "web",
		makeContainer("hot", guarReq(100, 100), resize.PolicyNotRequired),
		makeContainer("restart-a", guarReq(100, 100), resize.PolicyRestartContainer),
	)
	registerPod(t, m, "web", spec)

	desired := makePodSpec("web", "web",
		makeContainer("hot", guarReq(250, 128), resize.PolicyNotRequired),
		makeContainer("restart-a", guarReq(100, 200), resize.PolicyRestartContainer),
	)
	res, err := m.SubmitResize(context.Background(), resize.ResizeRequest{PodKey: "web", Proposed: desired})
	if err == nil {
		t.Fatal("expected batch failure error")
	}
	if !errors.Is(err, errInjected) {
		t.Fatalf("error chain does not reach injected cause: %v", err)
	}
	if !errors.Is(err, resize.ErrRolledBack) {
		t.Fatalf("error must classify as rollback: %v", err)
	}
	var rb *resize.RollbackError
	if !errors.As(err, &rb) {
		t.Fatalf("want *RollbackError, got %T", err)
	}
	if res == nil || res.Phase != resize.PhaseRolledBack {
		t.Fatalf("result phase = %+v want RolledBack", res)
	}

	hotCalls := rt.CallsFor("ApplyResources", "hot-cid")
	if len(hotCalls) != 2 {
		t.Fatalf("hot apply calls = %d want forward+compensate (2): %+v", len(hotCalls), hotCalls)
	}
	if hotCalls[0].Desired.Limits.MemoryBytes != 128*testMiB {
		t.Fatalf("first hot call should be new spec: %+v", hotCalls[0].Desired)
	}
	if hotCalls[1].Desired.Limits.MemoryBytes != 100*testMiB || hotCalls[1].Desired.Limits.CPUMillis != 100 {
		t.Fatalf("compensation hot call should restore old spec: %+v", hotCalls[1].Desired)
	}
	if cur, ok := rt.CurrentResources("hot-cid"); !ok || cur != guarReq(100, 100) {
		t.Fatalf("hot runtime final view = %+v ok=%v want old spec", cur, ok)
	}
	if rt.RestartCount("restart-a-cid") != 0 {
		t.Fatal("failed batch must not restart containers")
	}

	snap, _ := m.Pod("web")
	if snap.Resize == nil || snap.Resize.Phase != resize.PhaseRolledBack {
		t.Fatalf("pod status = %+v want RolledBack", snap.Resize)
	}
	if snap.Allocated["hot"].MemoryBytes != 100*testMiB || snap.Allocated["restart-a"].MemoryBytes != 100*testMiB {
		t.Fatalf("allocated mutated after rollback: %+v", snap.Allocated)
	}
	if got := m.Node().Allocated.MemoryBytes; got != 200*testMiB {
		t.Fatalf("node allocated after rollback = %d want %d", got, 200*testMiB)
	}
}

// TestMemoryShrinkSafetyRollback covers the currentMemoryUsage safety-margin
// precheck and compensating rollback of a mid-batch runtime failure, asserting
// the Spec / AllocatedResources / runtime views stay atomic.
func TestMemoryShrinkSafetyRollback(t *testing.T) {
	t.Run("usage above safe margin aborts before mutation", func(t *testing.T) {
		rt := resize.NewFakeRuntime()
		m := newTestManager(2048, rt)
		oldReq := guarReq(100, 512)
		registerPod(t, m, "cache", makePodSpec("cache", "cache",
			makeContainer("cache", oldReq, resize.PolicyNotRequired)))
		rt.SetMemoryUsage("cache-cid", 480*testMiB) // 480Mi > floor(400*0.9)=360Mi

		desired := makePodSpec("cache", "cache",
			makeContainer("cache", guarReq(100, 400), resize.PolicyNotRequired))
		res, err := m.SubmitResize(context.Background(), resize.ResizeRequest{PodKey: "cache", Proposed: desired})
		if err == nil {
			t.Fatal("expected memory safety error")
		}
		var memErr *resize.MemorySafetyError
		if !errors.As(err, &memErr) {
			t.Fatalf("want *MemorySafetyError, got %T: %v", err, err)
		}
		if !errors.Is(err, resize.ErrMemorySafety) || !errors.Is(err, resize.ErrRolledBack) {
			t.Fatalf("error must wrap both sentinels: %v", err)
		}
		if memErr.CurrentUsage != 480*testMiB || memErr.NewLimit != 400*testMiB || memErr.SafeUsage != 360*testMiB {
			t.Fatalf("safety diagnostics = %+v", memErr)
		}
		if res == nil || res.Phase != resize.PhaseRolledBack {
			t.Fatalf("result phase = %+v want RolledBack", res)
		}
		if calls := rt.CallsFor("ApplyResources", "cache-cid"); len(calls) != 0 {
			t.Fatalf("no cgroup mutation allowed after precheck failure: %+v", calls)
		}
		if _, ok := rt.CurrentResources("cache-cid"); ok {
			t.Fatal("runtime must not hold the new limit")
		}
		snap, _ := m.Pod("cache")
		if snap.Resize.Reason != resize.ReasonMemorySafety || snap.Resize.Phase != resize.PhaseRolledBack {
			t.Fatalf("status = %+v", snap.Resize)
		}
		if snap.Allocated["cache"].MemoryBytes != 512*testMiB {
			t.Fatalf("allocated changed: %+v", snap.Allocated)
		}
		committed, _ := snap.Spec.Container("cache")
		if committed.Resources.Limits.MemoryBytes != 512*testMiB {
			t.Fatalf("spec limit changed after rollback: %+v", committed.Resources)
		}
		if got := m.Node().Allocated.MemoryBytes; got != 512*testMiB {
			t.Fatalf("node allocated = %d want 512Mi", got)
		}
	})

	t.Run("usage within margin allows shrink", func(t *testing.T) {
		rt := resize.NewFakeRuntime()
		m := newTestManager(2048, rt)
		registerPod(t, m, "cache", makePodSpec("cache", "cache",
			makeContainer("cache", guarReq(100, 512), resize.PolicyNotRequired)))
		rt.SetMemoryUsage("cache-cid", 300*testMiB) // <= 360Mi safe threshold
		desired := makePodSpec("cache", "cache",
			makeContainer("cache", guarReq(100, 400), resize.PolicyNotRequired))
		res := submitOK(t, m, resize.ResizeRequest{PodKey: "cache", Proposed: desired})
		if res.Phase != resize.PhaseCompleted {
			t.Fatalf("safe shrink phase = %q: %s", res.Phase, res.Status.Message)
		}
		cur, ok := rt.CurrentResources("cache-cid")
		if !ok || cur.Limits.MemoryBytes != 400*testMiB {
			t.Fatalf("runtime after shrink = %+v ok=%v", cur, ok)
		}
		if got := m.Node().Allocated.MemoryBytes; got != 400*testMiB {
			t.Fatalf("node allocated = %d want 400Mi", got)
		}
	})

	t.Run("boundary usage equals safe threshold is allowed", func(t *testing.T) {
		rt := resize.NewFakeRuntime()
		m := newTestManager(2048, rt)
		registerPod(t, m, "cache", makePodSpec("cache", "cache",
			makeContainer("cache", guarReq(100, 512), resize.PolicyNotRequired)))
		rt.SetMemoryUsage("cache-cid", 360*testMiB) // exactly floor(400*0.9)
		desired := makePodSpec("cache", "cache",
			makeContainer("cache", guarReq(100, 400), resize.PolicyNotRequired))
		res := submitOK(t, m, resize.ResizeRequest{PodKey: "cache", Proposed: desired})
		if res.Phase != resize.PhaseCompleted {
			t.Fatalf("boundary shrink phase = %q: %s", res.Phase, res.Status.Message)
		}
	})

	t.Run("runtime failure mid batch compensates earlier container", func(t *testing.T) {
		rt := resize.NewFakeRuntime()
		rt.ApplyHook = func(call resize.RuntimeCall) error {
			if call.ContainerID == "c2-cid" {
				return errInjected
			}
			return nil
		}
		m := newTestManager(2048, rt)
		oldEach := guarReq(100, 200)
		registerPod(t, m, "pair", makePodSpec("pair", "pair",
			makeContainer("c1", oldEach, resize.PolicyNotRequired),
			makeContainer("c2", oldEach, resize.PolicyNotRequired),
		))
		rt.SetMemoryUsage("c1-cid", 10*testMiB)
		rt.SetMemoryUsage("c2-cid", 10*testMiB)

		newEach := guarReq(100, 100)
		desired := makePodSpec("pair", "pair",
			makeContainer("c1", newEach, resize.PolicyNotRequired),
			makeContainer("c2", newEach, resize.PolicyNotRequired),
		)
		res, err := m.SubmitResize(context.Background(), resize.ResizeRequest{PodKey: "pair", Proposed: desired})
		if err == nil {
			t.Fatal("expected apply failure")
		}
		if !errors.Is(err, errInjected) || !errors.Is(err, resize.ErrRolledBack) {
			t.Fatalf("error chain = %v", err)
		}
		if res.Phase != resize.PhaseRolledBack {
			t.Fatalf("phase = %q want RolledBack", res.Phase)
		}

		if cur, ok := rt.CurrentResources("c1-cid"); !ok || cur != oldEach {
			t.Fatalf("c1 not compensated to old spec: %+v ok=%v", cur, ok)
		}
		if _, ok := rt.CurrentResources("c2-cid"); ok {
			t.Fatal("failed c2 must not have a stored applied spec")
		}
		c1Calls := rt.CallsFor("ApplyResources", "c1-cid")
		if len(c1Calls) != 2 || c1Calls[1].Desired != oldEach {
			t.Fatalf("c1 compensation calls = %+v", c1Calls)
		}
		snap, _ := m.Pod("pair")
		if snap.Allocated["c1"].MemoryBytes != 200*testMiB || snap.Allocated["c2"].MemoryBytes != 200*testMiB {
			t.Fatalf("allocation view not atomic: %+v", snap.Allocated)
		}
		if got := m.Node().Allocated.MemoryBytes; got != 400*testMiB {
			t.Fatalf("node allocated = %d want 400Mi", got)
		}
	})
}
