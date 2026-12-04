package saga_test

import (
	"context"
	"errors"
	"fmt"
	"math/rand"
	"path/filepath"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-c5612ade5a/saga"
)

// errSimulatedCrash is the sentinel panic value used by the crash injector.
// It stands for the orchestrator process dying at a WAL boundary.
var errSimulatedCrash = errors.New("simulated orchestrator crash")

// idemService models the downstream microservices. Every logical effect is
// keyed by the deterministic saga idempotency key and committed at most once,
// even when the orchestrator retries or replays after a crash.
type idemService struct {
	mu        sync.Mutex
	effects   map[string]int // idem key -> committed effect applications
	invokes   map[string]int // idem key -> action entries
	fwdOrder  []string
	compOrder []string
}

func newIdemService() *idemService {
	return &idemService{
		effects: map[string]int{},
		invokes: map[string]int{},
	}
}

func (s *idemService) Invoke(key string) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.invokes[key]++
}

// ApplyForward commits a forward effect exactly once per key.
func (s *idemService) ApplyForward(key, label string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.effects[key] > 0 {
		return nil
	}
	s.effects[key]++
	s.fwdOrder = append(s.fwdOrder, label)
	return nil
}

// ApplyCompensate commits a compensation effect exactly once per key.
func (s *idemService) ApplyCompensate(key, label string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.effects[key] > 0 {
		return nil
	}
	s.effects[key]++
	s.compOrder = append(s.compOrder, label)
	return nil
}

func (s *idemService) EffectCount(key string) int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.effects[key]
}

func (s *idemService) InvokeCount(key string) int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.invokes[key]
}

func (s *idemService) TotalInvokes() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	total := 0
	for _, n := range s.invokes {
		total += n
	}
	return total
}

func (s *idemService) CompOrderSnapshot() []string {
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]string(nil), s.compOrder...)
}

func (s *idemService) FwdOrderSnapshot() []string {
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]string(nil), s.fwdOrder...)
}

// crashController injects abrupt crashes at random WAL-boundary hook calls.
// Crashes are scheduled a few hook calls apart so that every chaos run really
// exercises at least one crash and keeps making progress afterwards.
type crashController struct {
	mu          sync.Mutex
	rng         *rand.Rand
	callCount   int
	nextCrashAt int
	crashes     int
	maxCrashes  int
}

func newCrashController(seed int64, maxCrashes int) *crashController {
	c := &crashController{
		rng:        rand.New(rand.NewSource(seed)),
		maxCrashes: maxCrashes,
	}
	c.nextCrashAt = 2 + c.rng.Intn(6)
	return c
}

func (c *crashController) tick() {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.callCount++
	if c.crashes >= c.maxCrashes {
		return
	}
	if c.callCount < c.nextCrashAt {
		return
	}
	c.crashes++
	c.nextCrashAt = c.callCount + 2 + c.rng.Intn(6)
	panic(errSimulatedCrash)
}

func (c *crashController) beforeHook(_ saga.SagaID, _ saga.StepID, _ saga.Phase, _ int, _ string) {
	c.tick()
}

func (c *crashController) afterHook(_ saga.SagaID, _ saga.StepID, _ int, _ string, _ error) {
	c.tick()
}

func (c *crashController) Hooks() *saga.Hooks {
	return &saga.Hooks{
		BeforeForwardAction:    c.beforeHook,
		AfterForwardAction:     c.afterHook,
		BeforeCompensateAction: c.beforeHook,
		AfterCompensateAction:  c.afterHook,
	}
}

func (c *crashController) CrashCount() int {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.crashes
}

// flakyCompensator fails a fixed number of compensation attempts (shared
// across engine restarts) before applying the idempotent compensation effect.
type flakyCompensator struct {
	mu    sync.Mutex
	fails map[saga.StepID]int
	calls map[saga.StepID]int
}

func newFlakyCompensator() *flakyCompensator {
	return &flakyCompensator{
		fails: map[saga.StepID]int{},
		calls: map[saga.StepID]int{},
	}
}

func (f *flakyCompensator) setFailures(id saga.StepID, times int) {
	f.mu.Lock()
	f.fails[id] = times
	f.mu.Unlock()
}

func (f *flakyCompensator) action(svc *idemService, id saga.StepID, label string) saga.Action {
	return func(ac *saga.ActionContext) error {
		f.mu.Lock()
		f.calls[id]++
		if f.fails[id] > 0 {
			f.fails[id]--
			f.mu.Unlock()
			return fmt.Errorf("flaky compensation for %s failed", id)
		}
		f.mu.Unlock()
		return svc.ApplyCompensate(ac.IdemKey, label)
	}
}

func (f *flakyCompensator) callCount(id saga.StepID) int {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.calls[id]
}

func mustGraph(t *testing.T, steps ...saga.Step) *saga.Graph {
	t.Helper()
	graph, err := saga.NewGraph(steps...)
	if err != nil {
		t.Fatalf("NewGraph: %v", err)
	}
	return graph
}

func idemForwardHandler(svc *idemService, id saga.StepID) saga.Action {
	label := string(id)
	return func(ac *saga.ActionContext) error {
		svc.Invoke(ac.IdemKey)
		return svc.ApplyForward(ac.IdemKey, label)
	}
}

func idemCompensateHandler(svc *idemService, id saga.StepID) saga.Action {
	label := string(id)
	return func(ac *saga.ActionContext) error {
		svc.Invoke(ac.IdemKey)
		return svc.ApplyCompensate(ac.IdemKey, label)
	}
}

// countingCompensate records invocations without applying any effect; used to
// assert that forbidden compensators never run.
func countingCompensate(calls *map[saga.StepID]int, mu *sync.Mutex, id saga.StepID) saga.Action {
	return func(*saga.ActionContext) error {
		mu.Lock()
		(*calls)[id]++
		mu.Unlock()
		return nil
	}
}

func forbiddenAction(t *testing.T, description string) saga.Action {
	t.Helper()
	return func(*saga.ActionContext) error {
		t.Errorf("unexpected action invocation: %s", description)
		return nil
	}
}

type attemptResult struct {
	status  saga.Status
	crashed bool
	err     error
}

// runEngineAttempt opens a fresh FileLog handle on logName (same file across
// attempts), builds one Engine and runs it. A crash panic at a WAL hook is
// caught and reported via crashed=true so the caller can simulate a restart.
func runEngineAttempt(t *testing.T, dir, logName, sagaID string, graph *saga.Graph, handlers map[saga.StepID]saga.Handlers, hooks *saga.Hooks, backoff time.Duration, ctx context.Context) attemptResult {
	t.Helper()
	if ctx == nil {
		ctx = context.Background()
	}
	path := filepath.Join(dir, logName)
	log, err := saga.OpenFileLog(path)
	if err != nil {
		t.Fatalf("open execution log: %v", err)
	}
	engine, err := saga.NewEngine(saga.Config{
		SagaID:       saga.SagaID(sagaID),
		Graph:        graph,
		Handlers:     handlers,
		Log:          log,
		Hooks:        hooks,
		RetryBackoff: backoff,
	})
	if err != nil {
		_ = log.Close()
		t.Fatalf("NewEngine: %v", err)
	}

	result := attemptResult{}
	func() {
		defer func() {
			if recovered := recover(); recovered != nil {
				if crashErr, ok := recovered.(error); ok && errors.Is(crashErr, errSimulatedCrash) {
					result.crashed = true
					return
				}
				panic(recovered)
			}
		}()
		status, runErr := engine.Run(ctx)
		result.status = status
		result.err = runErr
	}()

	if closeErr := log.Close(); closeErr != nil {
		t.Fatalf("close execution log: %v", closeErr)
	}
	return result
}

// convergeWithCrashes repeatedly restarts a fresh engine on the same log until
// one attempt runs to a terminal status without a simulated crash.
func convergeWithCrashes(t *testing.T, dir, sagaID string, graph *saga.Graph, buildHandlers func() map[saga.StepID]saga.Handlers, controller *crashController, backoff time.Duration, maxAttempts int) saga.Status {
	t.Helper()
	for attempt := 0; attempt < maxAttempts; attempt++ {
		handlers := buildHandlers()
		result := runEngineAttempt(t, dir, "saga.log", sagaID, graph, handlers, controller.Hooks(), backoff, context.Background())
		if result.err != nil {
			t.Fatalf("attempt %d: engine run failed: %v", attempt, result.err)
		}
		if !result.crashed {
			return result.status
		}
	}
	t.Fatalf("saga %s did not converge after %d attempts (crashes=%d)", sagaID, maxAttempts, controller.CrashCount())
	return ""
}

func readLogRecords(t *testing.T, dir, logName string) []saga.Record {
	t.Helper()
	log, err := saga.OpenFileLog(filepath.Join(dir, logName))
	if err != nil {
		t.Fatalf("open log for read: %v", err)
	}
	defer log.Close()
	records, err := log.Records()
	if err != nil {
		t.Fatalf("read log records: %v", err)
	}
	return records
}

// compensatableDAGSteps is the shared six-step DAG with two parallel branches
// before a join and a never-reached tail.
func compensatableDAGSteps() []saga.Step {
	return []saga.Step{
		{ID: "createOrder", Kind: saga.KindCompensatable},
		{ID: "reserveInventory", Kind: saga.KindCompensatable, DependsOn: []saga.StepID{"createOrder"}},
		{ID: "applyCoupon", Kind: saga.KindCompensatable, DependsOn: []saga.StepID{"createOrder"}},
		{ID: "chargePayment", Kind: saga.KindCompensatable, DependsOn: []saga.StepID{"createOrder"}},
		{ID: "shipOrder", Kind: saga.KindCompensatable, DependsOn: []saga.StepID{"reserveInventory", "applyCoupon", "chargePayment"}},
		{ID: "sendReceipt", Kind: saga.KindCompensatable, DependsOn: []saga.StepID{"shipOrder"}},
	}
}

// chaosDAGSteps is a mixed DAG: parallel compensatable branches converge at a
// Pivot, followed by parallel Retriable steps and a join.
func chaosDAGSteps() []saga.Step {
	return []saga.Step{
		{ID: "init", Kind: saga.KindCompensatable},
		{ID: "branchA", Kind: saga.KindCompensatable, DependsOn: []saga.StepID{"init"}},
		{ID: "branchB", Kind: saga.KindCompensatable, DependsOn: []saga.StepID{"init"}},
		{ID: "pivot", Kind: saga.KindPivot, DependsOn: []saga.StepID{"branchA", "branchB"}},
		{ID: "postA", Kind: saga.KindRetriable, DependsOn: []saga.StepID{"pivot"}},
		{ID: "postB", Kind: saga.KindRetriable, DependsOn: []saga.StepID{"pivot"}},
		{ID: "join", Kind: saga.KindRetriable, DependsOn: []saga.StepID{"postA", "postB"}},
	}
}

func assertStringSlice(t *testing.T, got, want []string, msg string) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("%s: got %v, want %v", msg, got, want)
	}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("%s: at %d got %q, want %q (full got=%v want=%v)", msg, i, got[i], want[i], got, want)
		}
	}
}

func hasRecordType(records []saga.Record, typ saga.RecordType) bool {
	for _, record := range records {
		if record.Type == typ {
			return true
		}
	}
	return false
}
