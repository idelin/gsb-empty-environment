package saga_test

import (
	"context"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sync"
	"sync/atomic"
	"testing"

	"prescreen.local/ps-c5612ade5a/saga"
)

// TestContextCancellationResume models a graceful orchestrator shutdown while
// a branch is in flight after committing. The canceled run returns
// context.Canceled with the intent/uncertain records durable; a fresh engine
// resumes the step with the same key and converges to COMPLETED exactly once.
func TestContextCancellationResume(t *testing.T) {
	dir := t.TempDir()
	graph := mustGraph(t, saga.Step{ID: "longStep", Kind: saga.KindRetriable})
	svc := newIdemService()

	started := make(chan struct{})
	var startOnce sync.Once
	var invocations atomic.Int32
	handlers := map[saga.StepID]saga.Handlers{
		"longStep": {Forward: func(ac *saga.ActionContext) error {
			svc.Invoke(ac.IdemKey)
			if err := svc.ApplyForward(ac.IdemKey, "longStep"); err != nil {
				return err
			}
			if invocations.Add(1) == 1 {
				startOnce.Do(func() { close(started) })
				<-ac.Done()
				return ac.Err()
			}
			return nil
		}},
	}

	ctx, cancel := context.WithCancel(context.Background())
	go func() {
		<-started
		cancel()
	}()
	first := runEngineAttempt(t, dir, "cancel.log", "cancel-saga", graph, handlers, nil, 0, ctx)
	if first.err == nil || !errors.Is(first.err, context.Canceled) {
		t.Fatalf("first run err=%v, want context.Canceled (status=%s crashed=%v)", first.err, first.status, first.crashed)
	}

	second := runEngineAttempt(t, dir, "cancel.log", "cancel-saga", graph, handlers, nil, 0, context.Background())
	if second.err != nil || second.status != saga.StatusCompleted {
		t.Fatalf("resume result=%+v", second)
	}
	key := saga.IdempotencyKey("cancel-saga", "longStep", saga.PhaseForward)
	if count := svc.EffectCount(key); count != 1 {
		t.Errorf("effect count=%d want 1 after cancel/resume", count)
	}
}

// TestChaosCrashReplayConverges runs many seeded chaos scenarios on a mixed
// DAG (parallel compensatable branches -> Pivot -> parallel Retriable tail).
// At random WAL boundaries the orchestrator "crashes" (panic); the test then
// discards the engine and starts a fresh one on the same fsynced log with the
// same downstream service. Every run must converge to COMPLETED and every
// forward effect must be applied exactly once thanks to the deterministic
// idempotency keys.
func TestChaosCrashReplayConverges(t *testing.T) {
	seeds := []int64{101, 202, 303, 404, 505, 606}
	for _, seed := range seeds {
		seed := seed
		t.Run(fmt.Sprintf("seed-%d", seed), func(t *testing.T) {
			t.Parallel()
			dir := t.TempDir()
			svc := newIdemService()
			graph := mustGraph(t, chaosDAGSteps()...)
			sagaID := saga.SagaID(fmt.Sprintf("chaos-completed-%d", seed))
			controller := newCrashController(seed, 5)

			buildHandlers := func() map[saga.StepID]saga.Handlers {
				handlers := map[saga.StepID]saga.Handlers{}
				for _, step := range graph.Steps() {
					h := saga.Handlers{Forward: idemForwardHandler(svc, step.ID)}
					if step.Kind == saga.KindCompensatable {
						h.Compensate = idemCompensateHandler(svc, step.ID)
					}
					handlers[step.ID] = h
				}
				return handlers
			}

			status := convergeWithCrashes(t, dir, string(sagaID), graph, buildHandlers, controller, 0, 100)
			if status != saga.StatusCompleted {
				t.Fatalf("converged status = %s, want COMPLETED (crashes=%d)", status, controller.CrashCount())
			}
			if controller.CrashCount() == 0 {
				t.Fatal("crash injector never triggered; chaos coverage is void")
			}

			for _, step := range graph.Steps() {
				key := saga.IdempotencyKey(sagaID, step.ID, saga.PhaseForward)
				if count := svc.EffectCount(key); count != 1 {
					t.Errorf("step %s: effect count=%d want 1 (invokes=%d)", step.ID, count, svc.InvokeCount(key))
				}
			}

			records := readLogRecords(t, dir, "saga.log")
			if !hasRecordType(records, saga.RecSagaCompleted) {
				t.Error("log missing SAGA_COMPLETED")
			}
			if hasRecordType(records, saga.RecSagaCompensating) || hasRecordType(records, saga.RecSagaCompensated) {
				t.Error("completed-path chaos saga must never enter compensation")
			}
			// Re-entry on the converged log is a terminal no-op.
			reentry := runEngineAttempt(t, dir, "saga.log", string(sagaID), graph, buildHandlers(), controller.Hooks(), 0, context.Background())
			if reentry.err != nil || reentry.status != saga.StatusCompleted || reentry.crashed {
				t.Fatalf("terminal reentry result=%+v", reentry)
			}
			for _, step := range graph.Steps() {
				key := saga.IdempotencyKey(sagaID, step.ID, saga.PhaseForward)
				if count := svc.EffectCount(key); count != 1 {
					t.Errorf("after reentry step %s effect count=%d want 1", step.ID, count)
				}
			}
		})
	}
}

// TestChaosCrashDuringCompensation runs the failing six-step DAG with random
// crashes injected across both forward and compensation WAL boundaries and
// flaky compensators. Restarted engines must resume the reverse-topo
// compensation sequence and converge to COMPENSATED with each compensation
// effect applied exactly once.
func TestChaosCrashDuringCompensation(t *testing.T) {
	seeds := []int64{11, 22, 33, 44}
	for _, seed := range seeds {
		seed := seed
		t.Run(fmt.Sprintf("seed-%d", seed), func(t *testing.T) {
			t.Parallel()
			dir := t.TempDir()
			svc := newIdemService()
			flaky := newFlakyCompensator()
			flaky.setFailures("createOrder", 2)
			flaky.setFailures("reserveInventory", 1)

			graph := mustGraph(t, compensatableDAGSteps()...)
			sagaID := saga.SagaID(fmt.Sprintf("chaos-compensated-%d", seed))
			controller := newCrashController(seed+9000, 7)

			buildHandlers := func() map[saga.StepID]saga.Handlers {
				return map[saga.StepID]saga.Handlers{
					"createOrder": {
						Forward:    idemForwardHandler(svc, "createOrder"),
						Compensate: flaky.action(svc, "createOrder", "createOrder"),
					},
					"reserveInventory": {
						Forward:    idemForwardHandler(svc, "reserveInventory"),
						Compensate: flaky.action(svc, "reserveInventory", "reserveInventory"),
					},
					"applyCoupon": {
						Forward:    idemForwardHandler(svc, "applyCoupon"),
						Compensate: idemCompensateHandler(svc, "applyCoupon"),
					},
					"chargePayment": {
						Forward: func(*saga.ActionContext) error {
							return fmt.Errorf("chargePayment declined (seed %d)", seed)
						},
						Compensate: func(*saga.ActionContext) error {
							t.Errorf("chargePayment must never be compensated")
							return nil
						},
					},
					"shipOrder": {
						Forward:    forbiddenAction(t, "shipOrder forward"),
						Compensate: func(*saga.ActionContext) error { return nil },
					},
					"sendReceipt": {
						Forward:    forbiddenAction(t, "sendReceipt forward"),
						Compensate: func(*saga.ActionContext) error { return nil },
					},
				}
			}

			status := convergeWithCrashes(t, dir, string(sagaID), graph, buildHandlers, controller, 0, 120)
			if status != saga.StatusCompensated {
				t.Fatalf("converged status = %s, want COMPENSATED (crashes=%d)", status, controller.CrashCount())
			}
			if controller.CrashCount() == 0 {
				t.Fatal("crash injector never triggered")
			}

			wantOrder := []string{"applyCoupon", "reserveInventory", "createOrder"}
			assertStringSlice(t, svc.CompOrderSnapshot(), wantOrder, "post-crash compensation order")
			for _, id := range wantOrder {
				key := saga.IdempotencyKey(sagaID, saga.StepID(id), saga.PhaseCompensate)
				if count := svc.EffectCount(key); count != 1 {
					t.Errorf("compensation %s effect count=%d want 1", id, count)
				}
			}

			records := readLogRecords(t, dir, "saga.log")
			if !hasRecordType(records, saga.RecSagaCompensated) {
				t.Error("log missing SAGA_COMPENSATED")
			}
			if hasRecordType(records, saga.RecSagaCompleted) {
				t.Error("rollback saga must not write SAGA_COMPLETED")
			}

			// A further restart stays terminal and changes nothing.
			reentry := runEngineAttempt(t, dir, "saga.log", string(sagaID), graph, buildHandlers(), controller.Hooks(), 0, context.Background())
			if reentry.err != nil || reentry.status != saga.StatusCompensated || reentry.crashed {
				t.Fatalf("terminal reentry result=%+v", reentry)
			}
			assertStringSlice(t, svc.CompOrderSnapshot(), wantOrder, "compensation order after reentry")
		})
	}
}

// TestRecoverFromTruncatedLog verifies reconstruction from a log whose tail
// is a torn partial line and from a file truncated byte-wise after a
// completed run. Both cases converge safely.
func TestRecoverFromTruncatedLog(t *testing.T) {
	t.Run("torn trailing line is ignored", func(t *testing.T) {
		dir := t.TempDir()
		path := filepath.Join(dir, "truncated.log")
		log, err := saga.OpenFileLog(path)
		if err != nil {
			t.Fatal(err)
		}
		if err := log.Append(saga.Record{SagaID: "trunc-saga", Type: saga.RecSagaStarted}); err != nil {
			t.Fatal(err)
		}
		if err := log.Close(); err != nil {
			t.Fatal(err)
		}

		// Simulate a crash mid-append: a partial JSON line without newline.
		file, err := os.OpenFile(path, os.O_WRONLY|os.O_APPEND, 0o644)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := file.WriteString(`{"seq":2,"saga_id":"trunc-saga","type":"STEP_STARTED","step_id":"x"`); err != nil {
			t.Fatal(err)
		}
		if err := file.Close(); err != nil {
			t.Fatal(err)
		}

		reopened, err := saga.OpenFileLog(path)
		if err != nil {
			t.Fatal(err)
		}
		records, err := reopened.Records()
		if err != nil {
			t.Fatalf("Records on torn log: %v", err)
		}
		if len(records) != 1 || records[0].Type != saga.RecSagaStarted {
			t.Fatalf("want only the intact SAGA_STARTED, got %+v", records)
		}
		if err := reopened.Close(); err != nil {
			t.Fatal(err)
		}
	})

	t.Run("byte-truncated completed log replays and converges", func(t *testing.T) {
		dir := t.TempDir()
		path := filepath.Join(dir, "byte-trunc.log")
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

		first := runEngineAttempt(t, dir, "byte-trunc.log", "byte-trunc", graph, handlers(), nil, 0, context.Background())
		if first.err != nil || first.status != saga.StatusCompleted {
			t.Fatalf("initial run: %+v", first)
		}

		info, err := os.Stat(path)
		if err != nil {
			t.Fatal(err)
		}
		// Cut the final SAGA_COMPLETED line mid-way.
		if err := os.Truncate(path, info.Size()-30); err != nil {
			t.Fatal(err)
		}

		recovered := runEngineAttempt(t, dir, "byte-trunc.log", "byte-trunc", graph, handlers(), nil, 0, context.Background())
		if recovered.err != nil {
			t.Fatalf("recovery run: %v", recovered.err)
		}
		if recovered.status != saga.StatusCompleted {
			t.Fatalf("recovered status=%s want COMPLETED", recovered.status)
		}
		for _, id := range []saga.StepID{"a", "b"} {
			key := saga.IdempotencyKey("byte-trunc", id, saga.PhaseForward)
			if count := svc.EffectCount(key); count != 1 {
				t.Errorf("step %s effect count=%d want 1 after truncation recovery", id, count)
			}
		}
		records := readLogRecords(t, dir, "byte-trunc.log")
		if !hasRecordType(records, saga.RecSagaCompleted) {
			t.Error("recovery must re-append SAGA_COMPLETED")
		}
	})
}
