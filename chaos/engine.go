package chaos

import (
	"context"
	"errors"
	"fmt"
	"io"
	"math"
	"sync"
	"sync/atomic"
	"time"
)

// KillSwitch is a process-wide external emergency stop. Trigger closes the
// signal channel exactly once; every run attached to the engine observes it
// and performs controlled reverse-order rollback.
type KillSwitch struct {
	once  sync.Once
	ch    chan struct{}
	fired atomic.Bool
}

// NewKillSwitch creates an unarmed kill switch.
func NewKillSwitch() *KillSwitch {
	return &KillSwitch{ch: make(chan struct{})}
}

// Trigger fires the emergency stop. Safe to call multiple times.
func (k *KillSwitch) Trigger() {
	k.once.Do(func() {
		k.fired.Store(true)
		close(k.ch)
	})
}

// C returns the channel closed by Trigger.
func (k *KillSwitch) C() <-chan struct{} {
	return k.ch
}

// Triggered reports whether Trigger has fired.
func (k *KillSwitch) Triggered() bool {
	return k.fired.Load()
}

// DirtyRegistry keeps the residual dirty-target manifest across runs so
// operators can reconcile unrecovered faults after the fact.
type DirtyRegistry struct {
	mu    sync.Mutex
	items []DirtyEntry
}

// Add appends a residual dirty entry.
func (r *DirtyRegistry) Add(entry DirtyEntry) {
	r.mu.Lock()
	r.items = append(r.items, entry)
	r.mu.Unlock()
}

// Snapshot returns a defensive copy of all recorded dirty entries.
func (r *DirtyRegistry) Snapshot() []DirtyEntry {
	r.mu.Lock()
	defer r.mu.Unlock()
	return append([]DirtyEntry(nil), r.items...)
}

// Option configures an Engine.
type Option func(*EngineConfig)

// WithGuardrails sets the hard blast-radius fence configuration.
func WithGuardrails(cfg GuardrailConfig) Option {
	return func(c *EngineConfig) { c.Guardrails = cfg }
}

// WithProbeInterval sets the default steady-state probe period.
// Per-probe Interval overrides it.
func WithProbeInterval(interval time.Duration) Option {
	return func(c *EngineConfig) { c.ProbeInterval = interval }
}

// WithRollback configures retry/backoff and the strict rollback deadline.
func WithRollback(cfg RollbackConfig) Option {
	return func(c *EngineConfig) { c.Rollback = cfg }
}

// WithKillSwitch attaches a shared external kill switch instead of the
// engine's internal one.
func WithKillSwitch(kill *KillSwitch) Option {
	return func(c *EngineConfig) { c.KillSwitch = kill }
}

// WithLedgerSink exports every ledger event as JSON lines to w.
func WithLedgerSink(w io.Writer) Option {
	return func(c *EngineConfig) { c.LedgerSink = w }
}

// WithCoordinator shares a coordination fence across multiple engines or
// injects a custom one.
func WithCoordinator(coordinator *Coordinator) Option {
	return func(c *EngineConfig) { c.Coordinator = coordinator }
}

// Engine is the chaos orchestration and safety-fencing engine. It is safe
// for concurrent Run calls.
type Engine struct {
	catalog TargetSource
	hook    Hook
	cfg     EngineConfig
	coord   *Coordinator
	dirty   *DirtyRegistry
	kill    *KillSwitch
}

// NewEngine builds an Engine with zero-dependency defaults. A nil hook is
// replaced by a successful no-op hook (dry-run semantics).
func NewEngine(catalog TargetSource, hook Hook, opts ...Option) (*Engine, error) {
	cfg := EngineConfig{
		ProbeInterval: 5 * time.Second,
		Guardrails: GuardrailConfig{
			MaxBlastRadiusPercent: 25,
			MaxAZsPerService:      1,
		},
		Rollback: RollbackConfig{
			Timeout:       30 * time.Second,
			MaxAttempts:   5,
			BackoffBase:   100 * time.Millisecond,
			BackoffFactor: 2,
			BackoffMax:    2 * time.Second,
		},
	}
	for _, opt := range opts {
		opt(&cfg)
	}

	rb := cfg.Rollback
	if rb.Timeout <= 0 {
		rb.Timeout = 30 * time.Second
	}
	if rb.MaxAttempts <= 0 {
		rb.MaxAttempts = 5
	}
	if rb.BackoffBase <= 0 {
		rb.BackoffBase = 100 * time.Millisecond
	}
	if rb.BackoffFactor <= 0 {
		rb.BackoffFactor = 2
	}
	if rb.BackoffMax <= 0 {
		rb.BackoffMax = 2 * time.Second
	}
	if rb.BackoffMax < rb.BackoffBase {
		rb.BackoffMax = rb.BackoffBase
	}
	cfg.Rollback = rb

	if cfg.ProbeInterval <= 0 {
		return nil, errors.New("chaos: probe interval must be positive")
	}
	if err := cfg.Guardrails.validate(); err != nil {
		return nil, err
	}
	if catalog == nil {
		return nil, errors.New("chaos: target catalog is required")
	}
	if hook == nil {
		hook = HookFunc{}
	}
	kill := cfg.KillSwitch
	if kill == nil {
		kill = NewKillSwitch()
	}
	coordinator := cfg.Coordinator
	if coordinator == nil {
		coordinator = NewCoordinator()
	}

	return &Engine{
		catalog: catalog,
		hook:    hook,
		cfg:     cfg,
		coord:   coordinator,
		dirty:   &DirtyRegistry{},
		kill:    kill,
	}, nil
}

// Kill triggers the engine-wide emergency stop for every running experiment.
func (e *Engine) Kill() { e.kill.Trigger() }

// KillSwitch returns the engine's kill switch.
func (e *Engine) KillSwitch() *KillSwitch { return e.kill }

// Coordinator returns the platform coordination fence.
func (e *Engine) Coordinator() *Coordinator { return e.coord }

// DirtyTargets returns the accumulated residual dirty-target manifest.
func (e *Engine) DirtyTargets() []DirtyEntry { return e.dirty.Snapshot() }

var runSequence atomic.Int64

func newRunID(planID string) string {
	return fmt.Sprintf("%s-run-%d-%d", planID, time.Now().UnixNano(), runSequence.Add(1))
}

// Run validates and fences the plan, executes it, and always produces a
// finalized [RunResult] with a hash-chained [Ledger]. Guardrail/overlap
// rejections return a non-nil result with StatusRejected plus the sentinel
// wrapped error; lifecycle aborts are reported via StatusAborted and a nil
// error unless recovery leaves dirty targets (then *RollbackError).
func (e *Engine) Run(ctx context.Context, plan Plan) (*RunResult, error) {
	if ctx == nil {
		ctx = context.Background()
	}
	if err := validatePlan(plan); err != nil {
		return nil, err
	}

	runID := newRunID(plan.ID)
	ledger := NewLedger(runID, e.cfg.LedgerSink)
	result := &RunResult{
		RunID:     runID,
		PlanID:    plan.ID,
		StartedAt: time.Now(),
		Ledger:    ledger,
	}

	defer func() {
		result.FinishedAt = time.Now()
		ledger.Append(EvtRunFinished, "run finished", map[string]string{
			"status":        string(result.Status),
			"abort_reason":  string(result.AbortReason),
			"injections":    itoa(len(result.Injections)),
			"rollbacks":     itoa(len(result.Rollbacks)),
			"dirty":         itoa(len(result.Dirty)),
			"ledger_events": itoa(len(ledger.Events())),
		})
	}()

	ledger.Append(EvtRunStarted, "experiment run accepted", map[string]string{
		"plan_id":   plan.ID,
		"plan_name": plan.Name,
		"actions":   itoa(len(plan.Actions)),
		"duration":  plan.Duration.String(),
	})

	targets, err := e.catalog.Resolve(ctx, plan.Selector)
	if err != nil {
		ledger.Append(EvtResolveFailed, err.Error(), nil)
		result.Status = StatusFailed
		result.Err = err
		return result, err
	}
	result.Targets = targets
	ledger.Append(EvtTargetsResolved, fmt.Sprintf("resolved %d target(s)", len(targets)), map[string]string{
		"count": itoa(len(targets)),
	})

	if len(targets) == 0 {
		err := fmt.Errorf("%w: selector %+v", ErrNoTargets, plan.Selector)
		ledger.Append(EvtGuardrailRejected, err.Error(), map[string]string{"code": CodeNoTargets})
		result.Status = StatusRejected
		result.Err = err
		return result, err
	}

	inventorySize := len(targets)
	if provider, ok := e.catalog.(InventorySizeProvider); ok {
		inventorySize = provider.InventorySize()
	}

	violations := evaluateGuardrails(targets, inventorySize, e.cfg.Guardrails)
	if len(violations) > 0 {
		guardErr := &GuardrailError{Violations: violations}
		fields := map[string]string{"violation_count": itoa(len(violations))}
		for index, violation := range violations {
			fields[fmt.Sprintf("code_%d", index)] = violation.Code
		}
		ledger.Append(EvtGuardrailRejected, guardErr.Error(), fields)
		result.Status = StatusRejected
		result.Err = guardErr
		return result, guardErr
	}
	ledger.Append(EvtGuardrailsPassed, "all hard guardrails passed", map[string]string{
		"inventory_size": itoa(inventorySize),
		"target_count":   itoa(len(targets)),
	})

	lease, err := e.coord.Acquire(runID, targets)
	if err != nil {
		fields := map[string]string{}
		var overlapErr *OverlapError
		if errors.As(err, &overlapErr) {
			fields["active_run_id"] = overlapErr.ActiveRunID
			fields["conflicting_targets"] = joinSorted(overlapErr.ConflictingTargets)
			fields["conflicting_domains"] = joinSorted(overlapErr.ConflictingDomains)
		}
		ledger.Append(EvtMutexConflict, err.Error(), fields)
		result.Status = StatusRejected
		result.Err = err
		return result, err
	}
	defer lease.Release()
	ledger.Append(EvtLeaseAcquired, "coordination lease acquired", map[string]string{
		"target_count": itoa(len(targets)),
	})

	runCtx, cancelRun := context.WithCancel(ctx)
	defer cancelRun()
	for _, signal := range e.killSignals(plan) {
		signal := signal
		go func() {
			select {
			case <-signal:
				cancelRun()
			case <-runCtx.Done():
			}
		}()
	}

	termErr := e.execute(runCtx, plan, result, ledger)

	lease.Release()
	ledger.Append(EvtLeaseReleased, "coordination lease released", nil)
	if termErr != nil {
		result.Err = termErr
	}
	return result, termErr
}

func (e *Engine) killSignals(plan Plan) []<-chan struct{} {
	signals := []<-chan struct{}{e.kill.C()}
	if plan.KillSwitch != nil {
		signals = append(signals, plan.KillSwitch)
	}
	return signals
}

// execute runs injection -> steady hold -> recovery and sets the result
// status. Recovery always runs exactly once per Run.
func (e *Engine) execute(runCtx context.Context, plan Plan, result *RunResult, ledger *Ledger) error {
	entries, injectErr := e.injectAll(runCtx, plan, result, ledger)
	result.Injections = entries

	if injectErr != nil {
		ledger.Append(EvtInjectionFailed, injectErr.Error(), nil)
		e.recover(plan, result, ledger, "injection_failure")
		result.Status = StatusFailed
		return e.joinRecoveryError(injectErr, result)
	}
	ledger.Append(EvtInjectionComplete, fmt.Sprintf("all %d injection(s) applied", len(entries)), nil)

	reason := e.hold(runCtx, plan, result, ledger)
	e.recover(plan, result, ledger, recoveryTrigger(reason))

	if reason == "" {
		result.Status = StatusCompleted
	} else {
		result.Status = StatusAborted
		result.AbortReason = reason
	}
	if len(result.Dirty) > 0 {
		return &RollbackError{Dirty: result.Dirty}
	}
	return nil
}

func (e *Engine) joinRecoveryError(injectErr error, result *RunResult) error {
	if len(result.Dirty) == 0 {
		return injectErr
	}
	return errors.Join(injectErr, &RollbackError{Dirty: result.Dirty})
}

func recoveryTrigger(reason AbortReason) string {
	if reason == "" {
		return "normal_duration_completed"
	}
	return string(reason)
}

// injectAll applies every (target, action) pair in a total deterministic
// order: targets in resolved order, actions in plan order. Sequence numbers
// establish the injection order that rollback walks in reverse.
func (e *Engine) injectAll(ctx context.Context, plan Plan, result *RunResult, ledger *Ledger) ([]AppliedInjection, error) {
	entries := make([]AppliedInjection, 0, len(result.Targets)*len(plan.Actions))
	seq := 0
	for _, target := range result.Targets {
		for _, action := range plan.Actions {
			seq++
			key := IdempotencyKey(result.RunID, seq, target.ID, action.Type)
			ledger.Append(EvtInjectionStart,
				fmt.Sprintf("inject %s on target %s", action.Type, target.ID),
				map[string]string{
					"seq":             itoa(seq),
					"target":          target.ID,
					"service":         target.Service,
					"az":              target.AZ,
					"action":          string(action.Type),
					"idempotency_key": key,
				})

			if err := ctx.Err(); err != nil {
				return entries, fmt.Errorf("%w: injection canceled before seq %d: %w", ErrInjection, seq, err)
			}
			if err := e.hook.Inject(ctx, target, action); err != nil {
				return entries, fmt.Errorf("%w: target=%s action=%s: %w", ErrInjection, target.ID, action.Type, err)
			}

			entry := AppliedInjection{
				Seq:            seq,
				Target:         target,
				Action:         action,
				IdempotencyKey: key,
				AppliedAt:      time.Now(),
			}
			entries = append(entries, entry)
			ledger.Append(EvtInjected,
				fmt.Sprintf("injection seq %d active on %s", seq, target.ID),
				map[string]string{
					"seq":             itoa(seq),
					"target":          target.ID,
					"action":          string(action.Type),
					"idempotency_key": key,
				})
		}
	}
	return entries, nil
}

// hold evaluates probes at a fixed period and waits for duration, kill
// signal or context cancellation. It returns "" for normal completion.
func (e *Engine) hold(runCtx context.Context, plan Plan, result *RunResult, ledger *Ledger) AbortReason {
	interval := e.cfg.ProbeInterval
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	durationTimer := time.NewTimer(plan.Duration)
	defer durationTimer.Stop()

	failures := make(map[string]int, len(plan.Probes))
	thresholds := make(map[string]int, len(plan.Probes))
	nextDue := make(map[string]time.Time, len(plan.Probes))
	startedAt := time.Now()
	for _, probe := range plan.Probes {
		threshold := probe.FailureThreshold
		if threshold <= 0 {
			threshold = 3
		}
		thresholds[probe.Name] = threshold
		probeInterval := probe.Interval
		if probeInterval <= 0 {
			probeInterval = e.cfg.ProbeInterval
		}
		nextDue[probe.Name] = startedAt.Add(probeInterval)
		if probeInterval < interval {
			interval = probeInterval
		}
	}
	// Recreate the ticker at the finest configured probe period so every
	// per-probe schedule is observed promptly; due filtering handles slower
	// probes.
	ticker.Reset(interval)

	for {
		select {
		case <-durationTimer.C:
			ledger.Append(EvtDurationElapsed, fmt.Sprintf("hold duration %s elapsed", plan.Duration), map[string]string{
				"duration": plan.Duration.String(),
			})
			return ""
		case <-runCtx.Done():
			reason := e.classifyAbort(plan)
			ledger.Append(EvtKillSignal, "run aborted by external signal or context cancellation", map[string]string{
				"reason": string(reason),
			})
			return reason
		case <-ticker.C:
			if len(plan.Probes) == 0 {
				continue
			}
			breachedProbe := e.evaluateProbes(runCtx, plan, time.Now(), nextDue, failures, thresholds, result, ledger)
			if breachedProbe != "" {
				ledger.Append(EvtSteadyStateBreach,
					fmt.Sprintf("steady-state probe %q reached consecutive failure threshold", breachedProbe),
					map[string]string{
						"probe":                breachedProbe,
						"consecutive_failures": itoa(failures[breachedProbe]),
						"threshold":            itoa(thresholds[breachedProbe]),
					})
				return AbortSteadyState
			}
		}
	}
}

func (e *Engine) classifyAbort(plan Plan) AbortReason {
	if e.kill.Triggered() {
		return AbortKillSwitch
	}
	if plan.KillSwitch != nil {
		select {
		case <-plan.KillSwitch:
			return AbortKillSwitch
		default:
		}
	}
	return AbortContext
}

func (e *Engine) evaluateProbes(ctx context.Context, plan Plan, now time.Time, nextDue map[string]time.Time, failures, thresholds map[string]int, result *RunResult, ledger *Ledger) string {
	for _, probe := range plan.Probes {
		probeInterval := probe.Interval
		if probeInterval <= 0 {
			probeInterval = e.cfg.ProbeInterval
		}
		if now.Before(nextDue[probe.Name]) {
			continue
		}
		nextDue[probe.Name] = now.Add(probeInterval)

		probeCtx := ctx
		var cancel context.CancelFunc
		if probe.Timeout > 0 {
			probeCtx, cancel = context.WithTimeout(ctx, probe.Timeout)
		}
		checkErr := probe.Check(probeCtx)
		if cancel != nil {
			cancel()
		}

		observation := ProbeObservation{Probe: probe.Name, At: time.Now()}
		if checkErr != nil {
			failures[probe.Name]++
			observation.Healthy = false
			observation.ConsecutiveFailures = failures[probe.Name]
			observation.Error = checkErr.Error()
		} else {
			failures[probe.Name] = 0
			observation.Healthy = true
		}
		result.ProbeObservations = append(result.ProbeObservations, observation)

		fields := map[string]string{
			"probe":                probe.Name,
			"healthy":              fmt.Sprintf("%t", observation.Healthy),
			"consecutive_failures": itoa(observation.ConsecutiveFailures),
			"threshold":            itoa(thresholds[probe.Name]),
		}
		if checkErr != nil {
			fields["error"] = checkErr.Error()
		}
		ledger.Append(EvtProbeEvaluated,
			fmt.Sprintf("probe %s healthy=%t consecutive=%d", probe.Name, observation.Healthy, observation.ConsecutiveFailures),
			fields)

		if failures[probe.Name] >= thresholds[probe.Name] {
			return probe.Name
		}
	}
	return ""
}

// recover walks applied injections in reverse order and invokes the
// idempotent rollback hook for each, retrying with exponential backoff.
// The whole phase is bounded by RollbackConfig.Timeout; entries that cannot
// be recovered are recorded as dirty and registered in the engine manifest.
//
// The rollback context is detached from the caller's context so that an
// abandoned caller cannot suppress the mandatory recovery; only the strict
// rollback deadline bounds it.
func (e *Engine) recover(plan Plan, result *RunResult, ledger *Ledger, trigger string) {
	cfg := e.cfg.Rollback
	ledger.Append(EvtRollbackStart, "reverse-order rollback initiated", map[string]string{
		"trigger":      trigger,
		"pending":      itoa(len(result.Injections)),
		"deadline":     cfg.Timeout.String(),
		"max_attempts": itoa(cfg.MaxAttempts),
	})

	rollbackCtx, cancel := context.WithTimeout(context.Background(), cfg.Timeout)
	defer cancel()

	records := make([]RollbackRecord, 0, len(result.Injections))
	dirty := make([]DirtyEntry, 0)
	for index := len(result.Injections) - 1; index >= 0; index-- {
		entry := result.Injections[index]
		record := e.rollbackOne(rollbackCtx, entry, cfg, ledger)
		records = append(records, record)
		if !record.Success {
			dirty = append(dirty, DirtyEntry{
				RunID:          result.RunID,
				IdempotencyKey: entry.IdempotencyKey,
				Target:         entry.Target,
				Action:         entry.Action,
				Attempts:       record.Attempts,
				Reason:         record.LastError,
				RecordedAt:     time.Now(),
			})
		}
	}

	result.Rollbacks = records
	result.Dirty = dirty
	for _, entry := range dirty {
		e.dirty.Add(entry)
	}

	recovered := len(records) - len(dirty)
	ledger.Append(EvtRollbackComplete, "rollback phase finished", map[string]string{
		"recovered": itoa(recovered),
		"dirty":     itoa(len(dirty)),
		"total":     itoa(len(records)),
	})
	if len(dirty) > 0 {
		ledger.Append(EvtDirtyResidual,
			fmt.Sprintf("%d residual dirty target(s) recorded for reconciliation", len(dirty)),
			map[string]string{"count": itoa(len(dirty))})
	}
}

// rollbackOne recovers a single injection with exponential-backoff retries
// against the stable idempotency key.
func (e *Engine) rollbackOne(ctx context.Context, entry AppliedInjection, cfg RollbackConfig, ledger *Ledger) RollbackRecord {
	record := RollbackRecord{
		Seq:            entry.Seq,
		IdempotencyKey: entry.IdempotencyKey,
		TargetID:       entry.Target.ID,
		Action:         entry.Action.Type,
	}
	attemptsMade := 0

	for attempt := 1; attempt <= cfg.MaxAttempts; attempt++ {
		if err := ctx.Err(); err != nil {
			record.Attempts = attemptsMade
			record.LastError = fmt.Sprintf("rollback not attempted within deadline: %v", err)
			ledger.Append(EvtRollbackDeadline, "rollback deadline reached before attempt", map[string]string{
				"seq":             itoa(entry.Seq),
				"target":          entry.Target.ID,
				"idempotency_key": entry.IdempotencyKey,
				"attempts_made":   itoa(attemptsMade),
			})
			return record
		}

		attemptsMade = attempt
		ledger.Append(EvtRollbackAttempt, "rollback attempt", map[string]string{
			"seq":             itoa(entry.Seq),
			"target":          entry.Target.ID,
			"action":          string(entry.Action.Type),
			"idempotency_key": entry.IdempotencyKey,
			"attempt":         itoa(attempt),
		})

		err := e.hook.Rollback(ctx, entry.Target, entry.Action, entry.IdempotencyKey)
		if err == nil {
			record.Success = true
			record.Attempts = attempt
			record.RolledBackAt = time.Now()
			ledger.Append(EvtRolledBack, "injection recovered", map[string]string{
				"seq":             itoa(entry.Seq),
				"target":          entry.Target.ID,
				"idempotency_key": entry.IdempotencyKey,
				"attempts":        itoa(attempt),
			})
			return record
		}

		record.LastError = err.Error()
		ledger.Append(EvtRollbackAttemptFail, "rollback attempt failed", map[string]string{
			"seq":             itoa(entry.Seq),
			"target":          entry.Target.ID,
			"idempotency_key": entry.IdempotencyKey,
			"attempt":         itoa(attempt),
			"error":           err.Error(),
		})

		if attempt == cfg.MaxAttempts {
			break
		}

		wait := backoffWait(cfg.BackoffBase, cfg.BackoffFactor, attempt, cfg.BackoffMax)
		timer := time.NewTimer(wait)
		select {
		case <-timer.C:
		case <-ctx.Done():
			timer.Stop()
			record.Attempts = attempt
			record.LastError = fmt.Sprintf("backoff interrupted by rollback deadline: %v (last hook error: %s)", ctx.Err(), err.Error())
			ledger.Append(EvtRollbackDeadline, "rollback deadline reached during backoff", map[string]string{
				"seq":             itoa(entry.Seq),
				"target":          entry.Target.ID,
				"idempotency_key": entry.IdempotencyKey,
				"attempts_made":   itoa(attempt),
				"next_wait":       wait.String(),
			})
			return record
		}
	}

	record.Attempts = attemptsMade
	ledger.Append(EvtRollbackExhausted, "rollback retries exhausted; target marked dirty", map[string]string{
		"seq":             itoa(entry.Seq),
		"target":          entry.Target.ID,
		"idempotency_key": entry.IdempotencyKey,
		"attempts":        itoa(attemptsMade),
		"last_error":      record.LastError,
	})
	return record
}

// backoffWait returns base * factor^(failedAttempt-1), capped at max.
func backoffWait(base time.Duration, factor float64, failedAttempt int, max time.Duration) time.Duration {
	wait := float64(base) * math.Pow(factor, float64(failedAttempt-1))
	if wait > float64(max) {
		wait = float64(max)
	}
	return time.Duration(wait)
}
