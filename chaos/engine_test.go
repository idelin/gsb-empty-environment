package chaos_test

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"reflect"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"prescreen.local/ps-4186be676a/chaos"
)

func TestRunReverseInjectionOrderAndIdempotentRetry(t *testing.T) {
	catalog := sampleCatalog()
	hook := NewScriptedHook()

	// The t1/loss injection fails its first two rollback attempts, then
	// succeeds — exercising exponential-backoff retry with the same key.
	hook.FailRollback = func(key string, attempt int) error {
		if strings.HasSuffix(key, "/t1/loss") && attempt <= 2 {
			return fmt.Errorf("injected transient rollback fault (attempt %d)", attempt)
		}
		return nil
	}
	engine := newTestEngine(t, catalog, hook, chaos.WithRollback(chaos.RollbackConfig{
		Timeout:       5 * time.Second,
		MaxAttempts:   5,
		BackoffBase:   time.Millisecond,
		BackoffFactor: 2,
		BackoffMax:    50 * time.Millisecond,
	}))
	ctx := context.Background()

	plan := testPlan("reverse-order", idsSelector("t1", "t2"), 30*time.Millisecond, latencyAction(), lossAction())
	result, err := engine.Run(ctx, plan)
	if err != nil {
		t.Fatalf("Run returned unexpected error: %v", err)
	}
	if result.Status != chaos.StatusCompleted {
		t.Fatalf("status = %s reason = %s", result.Status, result.AbortReason)
	}

	wantInjectOrder := []string{"t1:latency", "t1:loss", "t2:latency", "t2:loss"}
	if got := hook.InjectOrder(); !reflect.DeepEqual(got, wantInjectOrder) {
		t.Fatalf("injection order = %v, want %v", got, wantInjectOrder)
	}

	// The full hook call stream must walk injections in reverse order, with
	// each record's retries reusing the same key before the next target.
	wantCallKeys := make([]string, 0, len(result.Rollbacks))
	for _, record := range result.Rollbacks {
		for attempt := 0; attempt < record.Attempts; attempt++ {
			wantCallKeys = append(wantCallKeys, record.IdempotencyKey)
		}
	}
	if got := hook.RollbackKeys(); !reflect.DeepEqual(got, wantCallKeys) {
		t.Fatalf("rollback call stream is not reverse injection order with retries:\n got=%v\nwant=%v", got, wantCallKeys)
	}
	wantFirstOrder := []string{
		result.Injections[3].IdempotencyKey, // t2/loss
		result.Injections[2].IdempotencyKey, // t2/latency
		result.Injections[1].IdempotencyKey, // t1/loss
		result.Injections[0].IdempotencyKey, // t1/latency
	}
	firstSeen := make([]string, 0, 4)
	seen := map[string]bool{}
	for _, key := range hook.RollbackKeys() {
		if !seen[key] {
			seen[key] = true
			firstSeen = append(firstSeen, key)
		}
	}
	if !reflect.DeepEqual(firstSeen, wantFirstOrder) {
		t.Fatalf("distinct rollback target order = %v, want reverse %v", firstSeen, wantFirstOrder)
	}

	gotSeqs := []int{result.Rollbacks[0].Seq, result.Rollbacks[1].Seq, result.Rollbacks[2].Seq, result.Rollbacks[3].Seq}
	if wantSeqs := []int{4, 3, 2, 1}; !reflect.DeepEqual(gotSeqs, wantSeqs) {
		t.Fatalf("rollback seq order = %v, want %v", gotSeqs, wantSeqs)
	}

	flakyKey := result.Injections[1].IdempotencyKey
	flakyRecord := findRollbackRecord(result, "/t1/loss")
	if flakyRecord == nil {
		t.Fatal("missing rollback record for t1/loss")
	}
	if !flakyRecord.Success || flakyRecord.Attempts != 3 {
		t.Fatalf("flaky rollback record = success=%v attempts=%d, want success after 3 attempts",
			flakyRecord.Success, flakyRecord.Attempts)
	}
	if attempts := hook.Attempts(flakyKey); attempts != 3 {
		t.Fatalf("hook observed %d rollback calls for flaky key, want 3 (same idempotency key)", attempts)
	}
	if attempts := countLedgerField(result.Ledger, chaos.EvtRollbackAttempt, "idempotency_key", flakyKey); attempts != 3 {
		t.Fatalf("ledger rollback_attempt count for flaky key = %d, want 3", attempts)
	}
	if failures := countLedgerField(result.Ledger, chaos.EvtRollbackAttemptFail, "idempotency_key", flakyKey); failures != 2 {
		t.Fatalf("ledger rollback_attempt_failed count = %d, want 2", failures)
	}

	if hook.ActiveCount() != 0 {
		t.Fatalf("hook still reports %d active injections", hook.ActiveCount())
	}
	if len(result.Dirty) != 0 {
		t.Fatalf("expected no dirty targets, got %+v", result.Dirty)
	}
	if err := result.Ledger.Verify(); err != nil {
		t.Fatalf("ledger hash chain verify: %v", err)
	}
	for _, eventType := range []string{
		chaos.EvtRunStarted, chaos.EvtGuardrailsPassed, chaos.EvtLeaseAcquired,
		chaos.EvtInjectionStart, chaos.EvtInjected, chaos.EvtInjectionComplete,
		chaos.EvtRollbackStart, chaos.EvtRolledBack, chaos.EvtRollbackComplete,
		chaos.EvtLeaseReleased, chaos.EvtRunFinished,
	} {
		if !ledgerHasType(result.Ledger, eventType) {
			t.Errorf("ledger missing required event type %s", eventType)
		}
	}
}

func TestRunSteadyStateThresholdBreachAbortsAndRecovers(t *testing.T) {
	catalog := sampleCatalog()
	hook := NewScriptedHook()
	engine := newTestEngine(t, catalog, hook)
	ctx := context.Background()

	probe := chaos.Probe{
		Name:             "payment-steady-state",
		Interval:         8 * time.Millisecond,
		FailureThreshold: 3,
		Check: func(context.Context) error {
			return errors.New("error rate 12% above SLO threshold")
		},
	}
	plan := testPlan("ss-breach", idsSelector("t1"), 5*time.Second)
	plan.Probes = []chaos.Probe{probe}

	start := time.Now()
	result, err := engine.Run(ctx, plan)
	elapsed := time.Since(start)
	if err != nil {
		t.Fatalf("clean abort with successful rollback should return nil error, got %v", err)
	}
	if result.Status != chaos.StatusAborted || result.AbortReason != chaos.AbortSteadyState {
		t.Fatalf("status=%s reason=%s, want aborted/steady_state_breach", result.Status, result.AbortReason)
	}
	if elapsed > 2*time.Second {
		t.Fatalf("abort+recovery took %v, exceeds responsive limit", elapsed)
	}
	if len(result.Rollbacks) != 1 || !result.Rollbacks[0].Success {
		t.Fatalf("expected one successful rollback, got %+v", result.Rollbacks)
	}
	if hook.ActiveCount() != 0 {
		t.Fatal("injection still active after steady-state abort")
	}
	if len(result.ProbeObservations) < 3 {
		t.Fatalf("probe observations = %d, want at least 3", len(result.ProbeObservations))
	}
	last := result.ProbeObservations[len(result.ProbeObservations)-1]
	if last.Healthy || last.ConsecutiveFailures < 3 {
		t.Fatalf("final observation = %+v, want unhealthy with >=3 consecutive failures", last)
	}
	if !ledgerHasType(result.Ledger, chaos.EvtSteadyStateBreach) {
		t.Fatal("ledger missing steady_state_breach event")
	}
	breachEvents := 0
	for _, event := range result.Ledger.Events() {
		if event.Type == chaos.EvtSteadyStateBreach && event.Fields["probe"] == probe.Name {
			breachEvents++
		}
	}
	if breachEvents != 1 {
		t.Fatalf("steady_state_breach events = %d, want exactly 1", breachEvents)
	}
	if err := result.Ledger.Verify(); err != nil {
		t.Fatalf("ledger verify: %v", err)
	}
}

func TestRunProbeSuccessResetsConsecutiveFailures(t *testing.T) {
	catalog := sampleCatalog()
	hook := NewScriptedHook()
	engine := newTestEngine(t, catalog, hook)
	ctx := context.Background()

	var checks atomic.Int32
	probe := chaos.Probe{
		Name:             "recovering",
		Interval:         10 * time.Millisecond,
		FailureThreshold: 3,
		Check: func(context.Context) error {
			if checks.Add(1) <= 2 {
				return errors.New("transient probe failure")
			}
			return nil
		},
	}
	plan := testPlan("probe-reset", idsSelector("t1"), 300*time.Millisecond)
	plan.Probes = []chaos.Probe{probe}

	result, err := engine.Run(ctx, plan)
	if err != nil {
		t.Fatalf("Run error: %v", err)
	}
	if result.Status != chaos.StatusCompleted {
		t.Fatalf("status=%s reason=%s, want completed (failures reset before threshold)", result.Status, result.AbortReason)
	}
	sawHealthy := false
	for _, observation := range result.ProbeObservations {
		if observation.Healthy {
			sawHealthy = true
			if observation.ConsecutiveFailures != 0 {
				t.Fatalf("healthy observation kept consecutive=%d", observation.ConsecutiveFailures)
			}
		}
	}
	if !sawHealthy {
		t.Fatal("expected at least one healthy probe observation after recovery")
	}
	if ledgerHasType(result.Ledger, chaos.EvtSteadyStateBreach) {
		t.Fatal("steady-state breach should not be recorded when failures reset")
	}
	if hook.ActiveCount() != 0 {
		t.Fatal("rollback did not clear hook state")
	}
}

func TestRunExternalKillSwitchChannel(t *testing.T) {
	catalog := sampleCatalog()
	hook := NewScriptedHook()
	engine := newTestEngine(t, catalog, hook)
	ctx := context.Background()

	killCh := make(chan struct{})
	go func() {
		time.Sleep(40 * time.Millisecond)
		close(killCh)
	}()

	plan := testPlan("kill-channel", idsSelector("t1", "t2"), 5*time.Second)
	plan.KillSwitch = killCh

	start := time.Now()
	result, err := engine.Run(ctx, plan)
	elapsed := time.Since(start)
	if err != nil {
		t.Fatalf("kill-switch abort with clean rollback returned error: %v", err)
	}
	if result.Status != chaos.StatusAborted || result.AbortReason != chaos.AbortKillSwitch {
		t.Fatalf("status=%s reason=%s, want aborted/kill_switch", result.Status, result.AbortReason)
	}
	if elapsed > 2*time.Second {
		t.Fatalf("kill switch handling took %v", elapsed)
	}
	if len(result.Rollbacks) != 2 {
		t.Fatalf("rollback records = %d, want 2", len(result.Rollbacks))
	}
	for _, record := range result.Rollbacks {
		if !record.Success {
			t.Fatalf("rollback for %s failed: %s", record.TargetID, record.LastError)
		}
	}
	if !ledgerHasType(result.Ledger, chaos.EvtKillSignal) {
		t.Fatal("ledger missing kill_signal event")
	}
	if err := result.Ledger.Verify(); err != nil {
		t.Fatalf("ledger verify: %v", err)
	}
}

func TestEngineGlobalKillSwitchStopsRun(t *testing.T) {
	catalog := sampleCatalog()
	hook := NewScriptedHook()
	engine := newTestEngine(t, catalog, hook)
	ctx := context.Background()

	go func() {
		time.Sleep(40 * time.Millisecond)
		engine.Kill()
	}()

	plan := testPlan("global-kill", idsSelector("t3"), 5*time.Second)
	result, err := engine.Run(ctx, plan)
	if err != nil {
		t.Fatalf("global kill run error: %v", err)
	}
	if result.Status != chaos.StatusAborted || result.AbortReason != chaos.AbortKillSwitch {
		t.Fatalf("status=%s reason=%s", result.Status, result.AbortReason)
	}
	if len(result.Rollbacks) != 1 || !result.Rollbacks[0].Success {
		t.Fatalf("unexpected rollbacks: %+v", result.Rollbacks)
	}
}

func TestLedgerJSONLSinkAndExport(t *testing.T) {
	catalog := sampleCatalog()
	hook := NewScriptedHook()
	var sink bytes.Buffer
	engine := newTestEngine(t, catalog, hook, chaos.WithLedgerSink(&sink))

	result, err := engine.Run(context.Background(), testPlan("jsonl", idsSelector("t1"), 20*time.Millisecond))
	if err != nil {
		t.Fatalf("Run: %v", err)
	}
	if result.Ledger.SinkError() != nil {
		t.Fatalf("ledger sink error: %v", result.Ledger.SinkError())
	}

	lines := strings.Split(strings.TrimSpace(sink.String()), "\n")
	events := result.Ledger.Events()
	if len(lines) != len(events) {
		t.Fatalf("JSONL lines = %d, ledger events = %d", len(lines), len(events))
	}
	for index, line := range lines {
		var event chaos.Event
		if err := json.Unmarshal([]byte(line), &event); err != nil {
			t.Fatalf("line %d is not valid JSON: %v", index, err)
		}
		if event.Seq != events[index].Seq || event.Hash != events[index].Hash {
			t.Fatalf("JSONL line %d does not match ledger event", index)
		}
	}

	var export bytes.Buffer
	if err := result.Ledger.WriteJSONL(&export); err != nil {
		t.Fatalf("WriteJSONL: %v", err)
	}
	if export.Len() != sink.Len() {
		t.Fatalf("export size %d != sink size %d", export.Len(), sink.Len())
	}
	if err := result.Ledger.Verify(); err != nil {
		t.Fatalf("verify: %v", err)
	}
}
