package chaos_test

import (
	"context"
	"errors"
	"testing"
	"time"

	"prescreen.local/ps-4186be676a/chaos"
)

// TestRollbackPermanentFailureRetriesBackoffAndRecordsDirty verifies that a
// permanently failing rollback hook is retried with exponential backoff,
// that sibling injections still recover in reverse order, and that the
// unrecovered target lands in the residual dirty manifest (result + engine).
func TestRollbackPermanentFailureRetriesBackoffAndRecordsDirty(t *testing.T) {
	catalog := sampleCatalog()
	hook := NewScriptedHook()
	hook.FailRollback = func(key string, attempt int) error {
		if hasSuffix(key, "/t2/latency") {
			return errors.New("rollback agent unreachable on t2")
		}
		return nil
	}
	engine := newTestEngine(t, catalog, hook, chaos.WithRollback(chaos.RollbackConfig{
		Timeout:       5 * time.Second,
		MaxAttempts:   4,
		BackoffBase:   2 * time.Millisecond,
		BackoffFactor: 2,
		BackoffMax:    20 * time.Millisecond,
	}))

	plan := testPlan("dirty-t2", idsSelector("t1", "t2"), 20*time.Millisecond)
	start := time.Now()
	result, err := engine.Run(context.Background(), plan)
	elapsed := time.Since(start)

	if !errors.Is(err, chaos.ErrRollback) {
		t.Fatalf("want errors.Is(err, ErrRollback), got %v", err)
	}
	var rollbackErr *chaos.RollbackError
	if !errors.As(err, &rollbackErr) {
		t.Fatalf("want *RollbackError, got %T", err)
	}
	if len(rollbackErr.Dirty) != 1 {
		t.Fatalf("RollbackError dirty count = %d, want 1", len(rollbackErr.Dirty))
	}
	if rollbackErr.Dirty[0].Target.ID != "t2" {
		t.Fatalf("dirty target = %q, want t2", rollbackErr.Dirty[0].Target.ID)
	}
	if rollbackErr.Dirty[0].Attempts != 4 {
		t.Fatalf("dirty attempts = %d, want 4", rollbackErr.Dirty[0].Attempts)
	}

	if result.Status != chaos.StatusCompleted {
		t.Fatalf("experiment status = %s (duration completed normally)", result.Status)
	}
	if len(result.Dirty) != 1 || result.Dirty[0].Target.ID != "t2" {
		t.Fatalf("result dirty = %+v", result.Dirty)
	}
	engineDirty := engine.DirtyTargets()
	if len(engineDirty) != 1 || engineDirty[0].Target.ID != "t2" || engineDirty[0].RunID != result.RunID {
		t.Fatalf("engine dirty registry = %+v", engineDirty)
	}

	// Reverse traversal: t2 (last injected) is recovered first and burns
	// all retries; t1 is recovered afterwards and succeeds.
	calls := hook.RollbackOrder()
	if len(calls) != 5 {
		t.Fatalf("total hook rollback calls = %d, want 5 (4 for t2 + 1 for t1)", len(calls))
	}
	if calls[0].TargetID != "t2" {
		t.Fatalf("first rollback target = %q, want t2 (reverse order)", calls[0].TargetID)
	}
	if calls[len(calls)-1].TargetID != "t1" {
		t.Fatalf("last rollback target = %q, want t1", calls[len(calls)-1].TargetID)
	}
	for attempt, call := range calls[:4] {
		if call.TargetID != "t2" || call.Attempt != attempt+1 {
			t.Fatalf("t2 call %d unexpected: %+v", attempt, call)
		}
	}

	t2Record := findRollbackRecord(result, "/t2/latency")
	if t2Record == nil || t2Record.Success || t2Record.Attempts != 4 || t2Record.LastError == "" {
		t.Fatalf("t2 rollback record unexpected: %+v", t2Record)
	}
	t1Record := findRollbackRecord(result, "/t1/latency")
	if t1Record == nil || !t1Record.Success || t1Record.Attempts != 1 {
		t.Fatalf("t1 rollback record unexpected: %+v", t1Record)
	}
	if hook.ActiveCount() != 1 {
		t.Fatalf("expected only t2 to remain active, active count=%d", hook.ActiveCount())
	}
	if !ledgerHasType(result.Ledger, chaos.EvtRollbackExhausted) {
		t.Fatal("ledger missing rollback_exhausted event")
	}
	if !ledgerHasType(result.Ledger, chaos.EvtDirtyResidual) {
		t.Fatal("ledger missing dirty_residual event")
	}
	if countLedgerField(result.Ledger, chaos.EvtDirtyResidual, "count", "1") != 1 {
		t.Fatal("dirty_residual event count field wrong")
	}
	if err := result.Ledger.Verify(); err != nil {
		t.Fatalf("ledger verify: %v", err)
	}
	if elapsed > 2*time.Second {
		t.Fatalf("rollback phase with backoff took too long: %v", elapsed)
	}
}

// TestRollbackDeadlineIsStrict verifies the overall rollback deadline bounds
// recovery: a hook that blocks until the deadline is cut off, later targets
// are marked dirty without burning unbounded time, and the manifest is kept.
func TestRollbackDeadlineIsStrictAndRecordsSkippedDirty(t *testing.T) {
	catalog := sampleCatalog()
	hook := NewScriptedHook()
	hook.BlockRollbackUntilCtxDone = true
	engine := newTestEngine(t, catalog, hook, chaos.WithRollback(chaos.RollbackConfig{
		Timeout:       120 * time.Millisecond,
		MaxAttempts:   10,
		BackoffBase:   5 * time.Millisecond,
		BackoffFactor: 2,
		BackoffMax:    100 * time.Millisecond,
	}))

	plan := testPlan("deadline-dirty", idsSelector("t1", "t2", "t3"), 10*time.Millisecond)
	start := time.Now()
	result, err := engine.Run(context.Background(), plan)
	elapsed := time.Since(start)

	if !errors.Is(err, chaos.ErrRollback) {
		t.Fatalf("want ErrRollback, got %v", err)
	}
	if len(result.Dirty) != 3 {
		t.Fatalf("dirty count = %d, want 3 (all targets residual)", len(result.Dirty))
	}
	dirtyTargets := map[string]bool{}
	for _, entry := range result.Dirty {
		dirtyTargets[entry.Target.ID] = true
	}
	for _, want := range []string{"t1", "t2", "t3"} {
		if !dirtyTargets[want] {
			t.Fatalf("dirty manifest missing %s: %+v", want, result.Dirty)
		}
	}

	calls := hook.RollbackOrder()
	if len(calls) != 1 || calls[0].TargetID != "t3" {
		t.Fatalf("expected only the first reverse target (t3) to be called once before deadline, got %+v", calls)
	}
	if len(result.Rollbacks) != 3 {
		t.Fatalf("rollback records = %d, want 3", len(result.Rollbacks))
	}
	if result.Rollbacks[0].TargetID != "t3" || result.Rollbacks[0].Success {
		t.Fatalf("first reverse record unexpected: %+v", result.Rollbacks[0])
	}
	if elapsed > 2*time.Second {
		t.Fatalf("strict rollback deadline violated: run took %v", elapsed)
	}
	if !ledgerHasType(result.Ledger, chaos.EvtRollbackDeadline) {
		t.Fatal("ledger missing rollback_deadline event")
	}
	if err := result.Ledger.Verify(); err != nil {
		t.Fatalf("ledger verify: %v", err)
	}
}

// TestInjectionFailureRecoversAlreadyAppliedInReverse ensures an injection
// error mid-plan does not leave earlier faults active: applied injections are
// rolled back in reverse and the run is marked failed.
func TestInjectionFailureTriggersReverseRecovery(t *testing.T) {
	catalog := sampleCatalog()
	hook := NewScriptedHook()
	hook.InjectErr = map[string]error{
		"t2:latency": errors.New("injection backend refused action"),
	}
	engine := newTestEngine(t, catalog, hook)

	plan := testPlan("inject-fail", idsSelector("t1", "t2", "t3"), time.Second)
	result, err := engine.Run(context.Background(), plan)

	if !errors.Is(err, chaos.ErrInjection) {
		t.Fatalf("want ErrInjection, got %v", err)
	}
	if result.Status != chaos.StatusFailed {
		t.Fatalf("status = %s, want failed", result.Status)
	}
	if len(result.Injections) != 1 || result.Injections[0].Target.ID != "t1" {
		t.Fatalf("only t1 should be recorded as applied, got %+v", result.Injections)
	}
	if len(result.Rollbacks) != 1 || result.Rollbacks[0].TargetID != "t1" || !result.Rollbacks[0].Success {
		t.Fatalf("expected reverse recovery of t1, got %+v", result.Rollbacks)
	}
	if order := hook.InjectOrder(); len(order) != 2 || order[0] != "t1:latency" || order[1] != "t2:latency" {
		t.Fatalf("injection order = %v, want t1 then failed t2", order)
	}
	if hook.ActiveCount() != 0 {
		t.Fatal("applied t1 fault remained active after injection-failure recovery")
	}
	if engine.Coordinator().ActiveCount() != 0 {
		t.Fatal("lease leaked after failed injection run")
	}
	trigger := ""
	for _, event := range result.Ledger.Events() {
		if event.Type == chaos.EvtRollbackStart {
			trigger = event.Fields["trigger"]
		}
	}
	if trigger != "injection_failure" {
		t.Fatalf("rollback trigger = %q, want injection_failure", trigger)
	}
	if !ledgerHasType(result.Ledger, chaos.EvtInjectionFailed) {
		t.Fatal("ledger missing injection_failed event")
	}
	if err := result.Ledger.Verify(); err != nil {
		t.Fatalf("ledger verify: %v", err)
	}
}

// TestRollbackHookContractIdempotentReplay documents and checks the hook
// idempotency contract: repeating Rollback with the same key after success is
// safe and does not resurrect state.
func TestRollbackHookIdempotentReplay(t *testing.T) {
	hook := NewScriptedHook()
	target := sampleCatalog().All()[0]
	action := latencyAction()
	if err := hook.Inject(context.Background(), target, action); err != nil {
		t.Fatalf("inject: %v", err)
	}
	key := chaos.IdempotencyKey("run-x", 1, target.ID, action.Type)
	if err := hook.Rollback(context.Background(), target, action, key); err != nil {
		t.Fatalf("first rollback: %v", err)
	}
	if err := hook.Rollback(context.Background(), target, action, key); err != nil {
		t.Fatalf("idempotent replay rollback must succeed: %v", err)
	}
	if hook.ActiveCount() != 0 {
		t.Fatal("idempotent rollback left active state")
	}
	if hook.Attempts(key) != 2 {
		t.Fatalf("expected 2 recorded calls (retries/replay), got %d", hook.Attempts(key))
	}
}

func hasSuffix(value, suffix string) bool {
	return len(value) >= len(suffix) && value[len(value)-len(suffix):] == suffix
}
