package saga_test

import (
	"context"
	"errors"
	"fmt"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"prescreen.local/ps-c5612ade5a/saga"
)

// TestConcurrentBranchesReverseCompensation covers the core concurrency
// contract: when chargePayment fails while reserveInventory is in flight
// after committing its effect, the engine cancels the sibling, waits for its
// ambiguous terminal state, and compensates the required steps in strict
// reverse topological order.
func TestConcurrentBranchesReverseCompensation(t *testing.T) {
	dir := t.TempDir()
	graph := mustGraph(t, compensatableDAGSteps()...)
	svc := newIdemService()

	inventoryStarted := make(chan struct{})
	var inventoryStartOnce sync.Once

	reserveInventoryForward := func(ac *saga.ActionContext) error {
		svc.Invoke(ac.IdemKey)
		if err := svc.ApplyForward(ac.IdemKey, "reserveInventory"); err != nil {
			return err
		}
		inventoryStartOnce.Do(func() { close(inventoryStarted) })
		// The branch is in flight after its effect committed. The abort cancels
		// this context; the returned cancellation is classified as uncertain.
		select {
		case <-ac.Done():
			return ac.Err()
		case <-time.After(10 * time.Second):
			return errors.New("reserveInventory gate timed out")
		}
	}

	chargePaymentForward := func(ac *saga.ActionContext) error {
		svc.Invoke(ac.IdemKey)
		select {
		case <-inventoryStarted:
		case <-time.After(10 * time.Second):
			return errors.New("wait for inventory start timed out")
		}
		return errors.New("payment gateway declined")
	}

	compCalls := map[saga.StepID]int{}
	var compMu sync.Mutex

	handlers := map[saga.StepID]saga.Handlers{
		"createOrder": {
			Forward:    idemForwardHandler(svc, "createOrder"),
			Compensate: idemCompensateHandler(svc, "createOrder"),
		},
		"reserveInventory": {
			Forward:    reserveInventoryForward,
			Compensate: idemCompensateHandler(svc, "reserveInventory"),
		},
		"applyCoupon": {
			Forward:    idemForwardHandler(svc, "applyCoupon"),
			Compensate: idemCompensateHandler(svc, "applyCoupon"),
		},
		"chargePayment": {
			Forward:    chargePaymentForward,
			Compensate: countingCompensate(&compCalls, &compMu, "chargePayment"),
		},
		"shipOrder": {
			Forward:    forbiddenAction(t, "shipOrder forward after abort"),
			Compensate: countingCompensate(&compCalls, &compMu, "shipOrder"),
		},
		"sendReceipt": {
			Forward:    forbiddenAction(t, "sendReceipt forward after abort"),
			Compensate: countingCompensate(&compCalls, &compMu, "sendReceipt"),
		},
	}

	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	result := runEngineAttempt(t, dir, "saga.log", "branch-fail", graph, handlers, nil, 0, ctx)
	if result.err != nil {
		t.Fatalf("Run: %v", result.err)
	}
	if result.crashed {
		t.Fatal("unexpected crash in deterministic test")
	}
	if result.status != saga.StatusCompensated {
		t.Fatalf("status = %s, want COMPENSATED", result.status)
	}

	// Actual compensation effects happen in strict reverse topo order.
	wantCompOrder := []string{"applyCoupon", "reserveInventory", "createOrder"}
	assertStringSlice(t, svc.CompOrderSnapshot(), wantCompOrder, "compensation order")

	// Topological-order property for every compensated edge.
	compIndex := map[string]int{}
	for i, id := range svc.CompOrderSnapshot() {
		compIndex[id] = i
	}
	for _, step := range graph.Steps() {
		for _, dep := range step.DependsOn {
			down, downOK := compIndex[string(step.ID)]
			up, upOK := compIndex[string(dep)]
			if downOK && upOK && down >= up {
				t.Errorf("reverse-topo violation: compensation of %q (idx %d) must precede %q (idx %d)", step.ID, down, dep, up)
			}
		}
	}

	compMu.Lock()
	for id, n := range compCalls {
		if n != 0 {
			t.Errorf("compensator of %s invoked %d times, want 0", id, n)
		}
	}
	compMu.Unlock()

	// Each compensated effect applied exactly once via its idempotency key.
	sagaID := saga.SagaID("branch-fail")
	for _, id := range []saga.StepID{"applyCoupon", "reserveInventory", "createOrder"} {
		key := saga.IdempotencyKey(sagaID, id, saga.PhaseCompensate)
		if n := svc.EffectCount(key); n != 1 {
			t.Errorf("compensation effect for %s count=%d want 1", id, n)
		}
	}
	if n := svc.EffectCount(saga.IdempotencyKey(sagaID, "chargePayment", saga.PhaseForward)); n != 0 {
		t.Errorf("failed payment must not commit a forward effect, got %d", n)
	}

	// Log ordering: every forward terminal record precedes the first
	// compensation intent; the canceled sibling is recorded uncertain.
	records := readLogRecords(t, dir, "saga.log")
	var lastForwardTerminal, firstCompStarted = -1, -1
	var reserveUncertainFailed bool
	for i, record := range records {
		if record.SagaID != sagaID {
			continue
		}
		if record.Phase == saga.PhaseForward && (record.Type == saga.RecStepSucceeded || record.Type == saga.RecStepFailed) {
			lastForwardTerminal = i
			if record.StepID == "reserveInventory" && record.Type == saga.RecStepFailed && record.Uncertain {
				reserveUncertainFailed = true
			}
		}
		if record.Type == saga.RecStepStarted && record.Phase == saga.PhaseCompensate && firstCompStarted == -1 {
			firstCompStarted = i
		}
	}
	if !reserveUncertainFailed {
		t.Error("reserveInventory cancellation must be logged as an uncertain STEP_FAILED")
	}
	if lastForwardTerminal < 0 || firstCompStarted < 0 || firstCompStarted <= lastForwardTerminal {
		t.Fatalf("compensation started at record %d before all forward terminals settled (last=%d)", firstCompStarted, lastForwardTerminal)
	}
	if !hasRecordType(records, saga.RecSagaCompensated) {
		t.Error("log missing SAGA_COMPENSATED terminal marker")
	}
}

// TestPivotFailureTriggersRollback verifies that a failed Pivot (before it
// commits) triggers reverse-topo compensation of all succeeded predecessors,
// and that the pivot itself has no compensation.
func TestPivotFailureTriggersRollback(t *testing.T) {
	dir := t.TempDir()
	graph := mustGraph(t,
		saga.Step{ID: "createOrder", Kind: saga.KindCompensatable},
		saga.Step{ID: "reserveStock", Kind: saga.KindCompensatable, DependsOn: []saga.StepID{"createOrder"}},
		saga.Step{ID: "applyCoupon", Kind: saga.KindCompensatable, DependsOn: []saga.StepID{"createOrder"}},
		saga.Step{ID: "chargePivot", Kind: saga.KindPivot, DependsOn: []saga.StepID{"createOrder", "reserveStock"}},
	)
	svc := newIdemService()

	handlers := map[saga.StepID]saga.Handlers{
		"createOrder":  {Forward: idemForwardHandler(svc, "createOrder"), Compensate: idemCompensateHandler(svc, "createOrder")},
		"reserveStock": {Forward: idemForwardHandler(svc, "reserveStock"), Compensate: idemCompensateHandler(svc, "reserveStock")},
		"applyCoupon":  {Forward: idemForwardHandler(svc, "applyCoupon"), Compensate: idemCompensateHandler(svc, "applyCoupon")},
		"chargePivot":  {Forward: func(*saga.ActionContext) error { return errors.New("pivot transaction rejected") }},
	}

	result := runEngineAttempt(t, dir, "saga.log", "pivot-fail", graph, handlers, nil, 0, context.Background())
	if result.err != nil {
		t.Fatalf("Run: %v", result.err)
	}
	if result.status != saga.StatusCompensated {
		t.Fatalf("status = %s, want COMPENSATED", result.status)
	}
	assertStringSlice(t, svc.CompOrderSnapshot(), []string{"applyCoupon", "reserveStock", "createOrder"}, "pivot-failure compensation order")

	records := readLogRecords(t, dir, "saga.log")
	var pivotFailed, pivotCompRecord bool
	for _, record := range records {
		if record.StepID == "chargePivot" && record.Type == saga.RecStepFailed && record.Phase == saga.PhaseForward {
			pivotFailed = true
		}
		if record.StepID == "chargePivot" && record.Phase == saga.PhaseCompensate {
			pivotCompRecord = true
		}
	}
	if !pivotFailed {
		t.Error("expected chargePivot STEP_FAILED record")
	}
	if pivotCompRecord {
		t.Error("a failed Pivot must not be compensated")
	}
}

// TestPivotCrossedForbidsRollback verifies the point-of-no-return rule: after
// the Pivot commits, failing Retriable steps are retried forward until success
// and no compensation record or compensator call ever happens.
func TestPivotCrossedForbidsRollback(t *testing.T) {
	dir := t.TempDir()
	graph := mustGraph(t,
		saga.Step{ID: "createOrder", Kind: saga.KindCompensatable},
		saga.Step{ID: "reserveStock", Kind: saga.KindCompensatable, DependsOn: []saga.StepID{"createOrder"}},
		saga.Step{ID: "commitPayment", Kind: saga.KindPivot, DependsOn: []saga.StepID{"createOrder", "reserveStock"}},
		saga.Step{ID: "shipGoods", Kind: saga.KindRetriable, DependsOn: []saga.StepID{"commitPayment"}},
		saga.Step{ID: "sendNotification", Kind: saga.KindRetriable, DependsOn: []saga.StepID{"commitPayment"}},
		saga.Step{ID: "trackDelivery", Kind: saga.KindRetriable, DependsOn: []saga.StepID{"shipGoods", "sendNotification"}},
	)
	svc := newIdemService()

	var shipAttempts atomic.Int32
	shipGoodsForward := func(ac *saga.ActionContext) error {
		svc.Invoke(ac.IdemKey)
		attempt := shipAttempts.Add(1)
		if attempt <= 2 {
			return fmt.Errorf("shipment service transient error %d", attempt)
		}
		return svc.ApplyForward(ac.IdemKey, "shipGoods")
	}

	compCalls := map[saga.StepID]int{}
	var compMu sync.Mutex
	mustNotCompensate := func(id saga.StepID) saga.Action {
		return countingCompensate(&compCalls, &compMu, id)
	}

	handlers := map[saga.StepID]saga.Handlers{
		"createOrder":      {Forward: idemForwardHandler(svc, "createOrder"), Compensate: mustNotCompensate("createOrder")},
		"reserveStock":     {Forward: idemForwardHandler(svc, "reserveStock"), Compensate: mustNotCompensate("reserveStock")},
		"commitPayment":    {Forward: idemForwardHandler(svc, "commitPayment")},
		"shipGoods":        {Forward: shipGoodsForward},
		"sendNotification": {Forward: idemForwardHandler(svc, "sendNotification")},
		"trackDelivery":    {Forward: idemForwardHandler(svc, "trackDelivery")},
	}

	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	result := runEngineAttempt(t, dir, "saga.log", "pivot-done", graph, handlers, nil, 0, ctx)
	if result.err != nil {
		t.Fatalf("Run: %v", result.err)
	}
	if result.status != saga.StatusCompleted {
		t.Fatalf("status = %s, want COMPLETED", result.status)
	}

	compMu.Lock()
	for id, n := range compCalls {
		if n != 0 {
			t.Errorf("compensator of %s called %d times after pivot crossed", id, n)
		}
	}
	compMu.Unlock()
	if got := shipAttempts.Load(); got != 3 {
		t.Errorf("shipGoods attempts = %d, want 3 (2 failures then success)", got)
	}
	sagaID := saga.SagaID("pivot-done")
	if n := svc.EffectCount(saga.IdempotencyKey(sagaID, "shipGoods", saga.PhaseForward)); n != 1 {
		t.Errorf("shipGoods effect count=%d want 1", n)
	}

	records := readLogRecords(t, dir, "saga.log")
	var compRecords int
	var compMarker, compDone bool
	shipStarted, shipFailed, shipSucceeded := 0, 0, 0
	pivotSucceededAt, shipSucceededAt := -1, -1
	for i, record := range records {
		if record.SagaID != sagaID {
			continue
		}
		if record.Phase == saga.PhaseCompensate {
			compRecords++
		}
		switch record.Type {
		case saga.RecSagaCompensating, saga.RecSagaCompensated:
			compMarker = true
		case saga.RecSagaCompleted:
			compDone = true
		case saga.RecStepStarted:
			if record.StepID == "shipGoods" && record.Phase == saga.PhaseForward {
				shipStarted++
			}
		case saga.RecStepFailed:
			if record.StepID == "shipGoods" && record.Phase == saga.PhaseForward {
				shipFailed++
			}
		case saga.RecStepSucceeded:
			if record.StepID == "commitPayment" && record.Phase == saga.PhaseForward {
				pivotSucceededAt = i
			}
			if record.StepID == "shipGoods" && record.Phase == saga.PhaseForward {
				shipSucceeded++
				shipSucceededAt = i
			}
		}
	}
	if compRecords != 0 || compMarker {
		t.Errorf("post-pivot failure must not trigger compensation: compRecords=%d compMarker=%v", compRecords, compMarker)
	}
	if !compDone {
		t.Error("missing SAGA_COMPLETED marker")
	}
	if shipStarted != 3 || shipFailed != 2 || shipSucceeded != 1 {
		t.Errorf("shipGoods log counts: started=%d failed=%d succeeded=%d, want 3/2/1", shipStarted, shipFailed, shipSucceeded)
	}
	if pivotSucceededAt < 0 || shipSucceededAt <= pivotSucceededAt {
		t.Errorf("shipGoods success must follow pivot success (pivot=%d ship=%d)", pivotSucceededAt, shipSucceededAt)
	}
}

// TestIdempotencyKeyDeduplication verifies the deterministic key contract and
// the exactly-once effect guarantee when a response is lost after commit
// (network timeout replay) for both forward retries and compensation retries.
func TestIdempotencyKeyDeduplication(t *testing.T) {
	sagaID := saga.SagaID("idem-saga")

	k1 := saga.IdempotencyKey(sagaID, "pay", saga.PhaseForward)
	k2 := saga.IdempotencyKey(sagaID, "pay", saga.PhaseForward)
	kComp := saga.IdempotencyKey(sagaID, "pay", saga.PhaseCompensate)
	kOtherStep := saga.IdempotencyKey(sagaID, "other", saga.PhaseForward)
	if k1 != k2 {
		t.Fatal("idempotency key must be deterministic")
	}
	if k1 == kComp || k1 == kOtherStep {
		t.Fatal("idempotency key must distinguish phase and step")
	}
	if k1 == "" || k1 != "saga-idem-v1|idem-saga|pay|forward" {
		t.Fatalf("unexpected key format: %q", k1)
	}

	// Forward timeout-after-commit on a Retriable step: the first attempt
	// commits the charge but loses the response; the retry reuses the key and
	// the service deduplicates.
	t.Run("forward timeout replay", func(t *testing.T) {
		dir := t.TempDir()
		graph := mustGraph(t, saga.Step{ID: "pay", Kind: saga.KindRetriable})
		svc := newIdemService()
		var attempts atomic.Int32
		handlers := map[saga.StepID]saga.Handlers{
			"pay": {Forward: func(ac *saga.ActionContext) error {
				svc.Invoke(ac.IdemKey)
				if attempts.Add(1) == 1 {
					if err := svc.ApplyForward(ac.IdemKey, "charge"); err != nil {
						return err
					}
					return saga.ErrOutcomeUnknown
				}
				return svc.ApplyForward(ac.IdemKey, "charge")
			}},
		}
		result := runEngineAttempt(t, dir, "saga.log", string(sagaID), graph, handlers, nil, 0, context.Background())
		if result.err != nil || result.status != saga.StatusCompleted {
			t.Fatalf("result=%+v err=%v", result.status, result.err)
		}
		key := saga.IdempotencyKey(sagaID, "pay", saga.PhaseForward)
		if got := svc.EffectCount(key); got != 1 {
			t.Errorf("charge effect count=%d want exactly 1 (invokes=%d)", got, svc.InvokeCount(key))
		}
		if got := svc.InvokeCount(key); got != 2 {
			t.Errorf("action invocations=%d want 2 (timeout replay)", got)
		}
	})

	// Compensation timeout-after-commit on a Compensatable step during an
	// abort triggered by a sibling failure: the compensator must not double
	// refund/release.
	t.Run("compensation timeout replay", func(t *testing.T) {
		dir := t.TempDir()
		graph := mustGraph(t,
			saga.Step{ID: "refund", Kind: saga.KindCompensatable},
			saga.Step{ID: "bad", Kind: saga.KindCompensatable},
		)
		svc := newIdemService()
		var compAttempts atomic.Int32
		handlers := map[saga.StepID]saga.Handlers{
			"refund": {
				Forward: idemForwardHandler(svc, "refund"),
				Compensate: func(ac *saga.ActionContext) error {
					svc.Invoke(ac.IdemKey)
					if compAttempts.Add(1) == 1 {
						if err := svc.ApplyCompensate(ac.IdemKey, "refund"); err != nil {
							return err
						}
						return saga.ErrOutcomeUnknown
					}
					return svc.ApplyCompensate(ac.IdemKey, "refund")
				},
			},
			"bad": {
				Forward: func(*saga.ActionContext) error { return errors.New("bad step failed") },
				Compensate: func(*saga.ActionContext) error {
					t.Errorf("definitively failed step must not be compensated")
					return nil
				},
			},
		}
		result := runEngineAttempt(t, dir, "saga.log", "idem-comp", graph, handlers, nil, 0, context.Background())
		if result.err != nil || result.status != saga.StatusCompensated {
			t.Fatalf("status=%s err=%v", result.status, result.err)
		}
		key := saga.IdempotencyKey("idem-comp", "refund", saga.PhaseCompensate)
		if got := svc.EffectCount(key); got != 1 {
			t.Errorf("compensation effect count=%d want exactly 1 (invokes=%d)", got, svc.InvokeCount(key))
		}
		if got := svc.InvokeCount(key); got != 2 {
			t.Errorf("compensator invocations=%d want 2", got)
		}
	})
}

// TestIdempotentReentry verifies that reopening the same log and running a
// second engine on a terminal saga is a no-op: no new records, no new effects.
func TestIdempotentReentry(t *testing.T) {
	dir := t.TempDir()
	graph := mustGraph(t,
		saga.Step{ID: "a", Kind: saga.KindCompensatable},
		saga.Step{ID: "b", Kind: saga.KindRetriable, DependsOn: []saga.StepID{"a"}},
	)
	svc := newIdemService()
	handlers := func() map[saga.StepID]saga.Handlers {
		return map[saga.StepID]saga.Handlers{
			"a": {Forward: idemForwardHandler(svc, "a"), Compensate: idemCompensateHandler(svc, "a")},
			"b": {Forward: idemForwardHandler(svc, "b")},
		}
	}

	first := runEngineAttempt(t, dir, "saga.log", "reentry", graph, handlers(), nil, 0, context.Background())
	if first.err != nil || first.status != saga.StatusCompleted {
		t.Fatalf("first run status=%s err=%v", first.status, first.err)
	}
	recordsBefore := len(readLogRecords(t, dir, "saga.log"))
	effectsBefore := map[string]int{}
	for key, n := range svc.effects {
		effectsBefore[key] = n
	}

	second := runEngineAttempt(t, dir, "saga.log", "reentry", graph, handlers(), nil, 0, context.Background())
	if second.err != nil || second.status != saga.StatusCompleted {
		t.Fatalf("reentry status=%s err=%v", second.status, second.err)
	}
	recordsAfter := readLogRecords(t, dir, "saga.log")
	if len(recordsAfter) != recordsBefore {
		t.Errorf("reentry appended %d new records (before=%d)", len(recordsAfter)-recordsBefore, recordsBefore)
	}
	for key, n := range effectsBefore {
		if got := svc.EffectCount(key); got != n {
			t.Errorf("reentry changed effect count for %s: %d -> %d", key, n, got)
		}
	}
}

// TestGraphAndConfigValidation covers the static safety rules.
func TestGraphAndConfigValidation(t *testing.T) {
	if _, err := saga.NewGraph(
		saga.Step{ID: "a", Kind: saga.KindCompensatable, DependsOn: []saga.StepID{"b"}},
		saga.Step{ID: "b", Kind: saga.KindCompensatable, DependsOn: []saga.StepID{"a"}},
	); err == nil {
		t.Error("expected cycle error")
	}
	if _, err := saga.NewGraph(saga.Step{ID: "a", Kind: saga.KindCompensatable, DependsOn: []saga.StepID{"ghost"}}); err == nil {
		t.Error("expected unknown dependency error")
	}
	if _, err := saga.NewGraph(
		saga.Step{ID: "a", Kind: saga.KindCompensatable},
		saga.Step{ID: "a", Kind: saga.KindRetriable},
	); err == nil {
		t.Error("expected duplicate ID error")
	}
	if _, err := saga.NewGraph(
		saga.Step{ID: "p1", Kind: saga.KindPivot},
		saga.Step{ID: "p2", Kind: saga.KindPivot, DependsOn: []saga.StepID{"p1"}},
	); err == nil {
		t.Error("expected multi-pivot-on-path error")
	}
	if _, err := saga.NewGraph(
		saga.Step{ID: "p", Kind: saga.KindPivot},
		saga.Step{ID: "c", Kind: saga.KindCompensatable, DependsOn: []saga.StepID{"p"}},
	); err == nil {
		t.Error("expected post-pivot Compensatable rejection")
	}
	// Two pivots on disjoint alternative paths (common root, no path between
	// the pivots) is legal: each source-to-sink path contains exactly one.
	if _, err := saga.NewGraph(
		saga.Step{ID: "root", Kind: saga.KindCompensatable},
		saga.Step{ID: "p1", Kind: saga.KindPivot, DependsOn: []saga.StepID{"root"}},
		saga.Step{ID: "p2", Kind: saga.KindPivot, DependsOn: []saga.StepID{"root"}},
		saga.Step{ID: "r1", Kind: saga.KindRetriable, DependsOn: []saga.StepID{"p1"}},
		saga.Step{ID: "r2", Kind: saga.KindRetriable, DependsOn: []saga.StepID{"p2"}},
	); err != nil {
		t.Errorf("disjoint-path pivots should be valid: %v", err)
	}

	graph := mustGraph(t, saga.Step{ID: "c", Kind: saga.KindCompensatable})
	log := saga.NewMemoryLog()
	if _, err := saga.NewEngine(saga.Config{SagaID: "s", Graph: graph, Log: log, Handlers: map[saga.StepID]saga.Handlers{
		"c": {Forward: func(*saga.ActionContext) error { return nil }},
	}}); err == nil {
		t.Error("expected missing compensation handler error")
	}
	if _, err := saga.NewEngine(saga.Config{SagaID: "s", Graph: graph, Log: log, Handlers: map[saga.StepID]saga.Handlers{
		"c": {Forward: nil, Compensate: func(*saga.ActionContext) error { return nil }},
	}}); err == nil {
		t.Error("expected missing forward handler error")
	}
}

func TestMemoryLogRoundTrip(t *testing.T) {
	log := saga.NewMemoryLog()
	records := []saga.Record{
		{SagaID: "s", Type: saga.RecSagaStarted},
		{SagaID: "s", StepID: "a", Type: saga.RecStepStarted, Phase: saga.PhaseForward, Attempt: 1, IdemKey: "k"},
		{SagaID: "s", StepID: "a", Type: saga.RecStepSucceeded, Phase: saga.PhaseForward, Attempt: 1, IdemKey: "k"},
	}
	for _, record := range records {
		if err := log.Append(record); err != nil {
			t.Fatal(err)
		}
	}
	got, err := log.Records()
	if err != nil || len(got) != 3 {
		t.Fatalf("Records = %d, err=%v", len(got), err)
	}
}
