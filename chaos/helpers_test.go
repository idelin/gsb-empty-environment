package chaos_test

import (
	"context"
	"fmt"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-4186be676a/chaos"
)

// rollbackCall records one observed Rollback invocation.
type rollbackCall struct {
	Key      string
	TargetID string
	Action   chaos.ActionType
	Attempt  int
	At       time.Time
}

// ScriptedHook is a concurrency-safe Hook double with scripted failure
// injection and idempotent recovery semantics.
type ScriptedHook struct {
	mu sync.Mutex

	injectOrder   []string
	rollbackCalls []rollbackCall
	active        map[string]bool
	attempts      map[string]int

	// InjectErr maps "targetID:action" to an injection error.
	InjectErr map[string]error
	// FailRollback is invoked on every Rollback call with the stable engine
	// idempotency key and the per-key attempt number (1-based). A non-nil
	// error simulates a failed recovery attempt.
	FailRollback func(key string, attempt int) error
	// AlwaysFail keys (engine idempotency keys) fail every rollback attempt.
	AlwaysFail map[string]bool

	InjectDelay               time.Duration
	RollbackDelay             time.Duration
	BlockRollbackUntilCtxDone bool
}

func NewScriptedHook() *ScriptedHook {
	return &ScriptedHook{
		active:   make(map[string]bool),
		attempts: make(map[string]int),
	}
}

func hookLocalKey(target chaos.Target, action chaos.Action) string {
	return target.ID + ":" + string(action.Type)
}

func (h *ScriptedHook) Inject(ctx context.Context, target chaos.Target, action chaos.Action) error {
	if h.InjectDelay > 0 {
		select {
		case <-time.After(h.InjectDelay):
		case <-ctx.Done():
			return ctx.Err()
		}
	}
	localKey := hookLocalKey(target, action)
	h.mu.Lock()
	h.injectOrder = append(h.injectOrder, localKey)
	injectErr := h.InjectErr[localKey]
	h.mu.Unlock()
	if injectErr != nil {
		return injectErr
	}
	h.mu.Lock()
	h.active[localKey] = true
	h.mu.Unlock()
	return nil
}

func (h *ScriptedHook) Rollback(ctx context.Context, target chaos.Target, action chaos.Action, idempotencyKey string) error {
	if h.RollbackDelay > 0 {
		select {
		case <-time.After(h.RollbackDelay):
		case <-ctx.Done():
			return ctx.Err()
		}
	}

	h.mu.Lock()
	h.attempts[idempotencyKey]++
	attempt := h.attempts[idempotencyKey]
	h.rollbackCalls = append(h.rollbackCalls, rollbackCall{
		Key:      idempotencyKey,
		TargetID: target.ID,
		Action:   action.Type,
		Attempt:  attempt,
		At:       time.Now(),
	})
	alwaysFail := h.AlwaysFail[idempotencyKey]
	failFn := h.FailRollback
	block := h.BlockRollbackUntilCtxDone
	h.mu.Unlock()

	if block {
		<-ctx.Done()
		return ctx.Err()
	}
	if alwaysFail {
		return fmt.Errorf("scripted permanent rollback failure for %s", idempotencyKey)
	}
	if failFn != nil {
		if err := failFn(idempotencyKey, attempt); err != nil {
			return err
		}
	}
	h.mu.Lock()
	delete(h.active, hookLocalKey(target, action))
	h.mu.Unlock()
	return nil
}

func (h *ScriptedHook) InjectOrder() []string {
	h.mu.Lock()
	defer h.mu.Unlock()
	return append([]string(nil), h.injectOrder...)
}

func (h *ScriptedHook) RollbackOrder() []rollbackCall {
	h.mu.Lock()
	defer h.mu.Unlock()
	return append([]rollbackCall(nil), h.rollbackCalls...)
}

func (h *ScriptedHook) RollbackKeys() []string {
	calls := h.RollbackOrder()
	keys := make([]string, 0, len(calls))
	for _, call := range calls {
		keys = append(keys, call.Key)
	}
	return keys
}

func (h *ScriptedHook) RollbackTargetOrder() []string {
	calls := h.RollbackOrder()
	targets := make([]string, 0, len(calls))
	for _, call := range calls {
		targets = append(targets, call.TargetID)
	}
	return targets
}

func (h *ScriptedHook) Attempts(key string) int {
	h.mu.Lock()
	defer h.mu.Unlock()
	return h.attempts[key]
}

func (h *ScriptedHook) ActiveCount() int {
	h.mu.Lock()
	defer h.mu.Unlock()
	return len(h.active)
}

// sampleCatalog builds a deterministic 10-instance inventory covering two
// AZs per service, protected core labels and a shared rack fault domain.
func sampleCatalog() *chaos.MemoryCatalog {
	return chaos.NewMemoryCatalog(
		chaos.Target{ID: "t1", Service: "api", AZ: "az-a", Labels: map[string]string{"tier": "web"}, FaultDomain: "node-1"},
		chaos.Target{ID: "t2", Service: "api", AZ: "az-a", Labels: map[string]string{"tier": "web"}, FaultDomain: "node-2"},
		chaos.Target{ID: "t3", Service: "api", AZ: "az-b", Labels: map[string]string{"tier": "web"}, FaultDomain: "node-3"},
		chaos.Target{ID: "t4", Service: "api", AZ: "az-b", Labels: map[string]string{"tier": "core"}, FaultDomain: "node-4"},
		chaos.Target{ID: "t5", Service: "pay", AZ: "az-a", Labels: map[string]string{"tier": "core"}, FaultDomain: "node-5"},
		chaos.Target{ID: "t6", Service: "pay", AZ: "az-c", Labels: map[string]string{"tier": "web"}, FaultDomain: "node-6"},
		chaos.Target{ID: "t7", Service: "auth", AZ: "az-a", Labels: map[string]string{"role": "protected", "tier": "web"}, FaultDomain: "node-7"},
		chaos.Target{ID: "t8", Service: "auth", AZ: "az-b", Labels: map[string]string{"role": "protected", "tier": "web"}, FaultDomain: "node-8"},
		chaos.Target{ID: "t9", Service: "web", AZ: "az-a", Labels: map[string]string{"tier": "edge"}, FaultDomain: "rack-7"},
		chaos.Target{ID: "t10", Service: "web", AZ: "az-a", Labels: map[string]string{"tier": "edge"}, FaultDomain: "rack-7"},
	)
}

// newTestEngine builds an engine with permissive fences and fast timers;
// pass chaos.WithGuardrails / chaos.WithRollback to override.
func newTestEngine(t *testing.T, catalog *chaos.MemoryCatalog, hook chaos.Hook, opts ...chaos.Option) *chaos.Engine {
	t.Helper()
	options := []chaos.Option{
		chaos.WithGuardrails(chaos.GuardrailConfig{MaxBlastRadiusPercent: 100, MaxAZsPerService: 3}),
		chaos.WithProbeInterval(5 * time.Millisecond),
		chaos.WithRollback(chaos.RollbackConfig{
			Timeout:       5 * time.Second,
			MaxAttempts:   5,
			BackoffBase:   time.Millisecond,
			BackoffFactor: 2,
			BackoffMax:    50 * time.Millisecond,
		}),
	}
	options = append(options, opts...)
	engine, err := chaos.NewEngine(catalog, hook, options...)
	if err != nil {
		t.Fatalf("NewEngine failed: %v", err)
	}
	return engine
}

func latencyAction() chaos.Action {
	return chaos.Action{Type: chaos.ActionLatency, Params: map[string]string{"latency_ms": "25"}}
}

func lossAction() chaos.Action {
	return chaos.Action{Type: chaos.ActionLoss, Params: map[string]string{"loss_percent": "10"}}
}

func testPlan(id string, selector chaos.Selector, duration time.Duration, actions ...chaos.Action) chaos.Plan {
	if len(actions) == 0 {
		actions = []chaos.Action{latencyAction()}
	}
	if duration <= 0 {
		duration = 40 * time.Millisecond
	}
	return chaos.Plan{ID: id, Name: id, Selector: selector, Actions: actions, Duration: duration}
}

func idsSelector(ids ...string) chaos.Selector {
	return chaos.Selector{IDs: ids}
}

func waitUntil(t *testing.T, timeout time.Duration, condition func() bool, description string) {
	t.Helper()
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		if condition() {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("timed out waiting for condition: %s", description)
}

func ledgerHasType(ledger *chaos.Ledger, eventType string) bool {
	for _, event := range ledger.Events() {
		if event.Type == eventType {
			return true
		}
	}
	return false
}

func countLedgerField(ledger *chaos.Ledger, eventType, fieldKey, fieldValue string) int {
	count := 0
	for _, event := range ledger.Events() {
		if event.Type != eventType {
			continue
		}
		if event.Fields[fieldKey] == fieldValue {
			count++
		}
	}
	return count
}

func hasViolationCode(err *chaos.GuardrailError, code string) bool {
	for _, violation := range err.Violations {
		if violation.Code == code {
			return true
		}
	}
	return false
}

func containsString(values []string, want string) bool {
	for _, value := range values {
		if value == want {
			return true
		}
	}
	return false
}

func findRollbackRecord(result *chaos.RunResult, keySuffix string) *chaos.RollbackRecord {
	for index := range result.Rollbacks {
		key := result.Rollbacks[index].IdempotencyKey
		if len(key) >= len(keySuffix) && key[len(key)-len(keySuffix):] == keySuffix {
			return &result.Rollbacks[index]
		}
	}
	return nil
}

type runOutcome struct {
	result *chaos.RunResult
	err    error
}
