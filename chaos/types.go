package chaos

import (
	"context"
	"errors"
	"io"
	"strings"
	"time"
)

// ActionType enumerates the injection actions understood by the engine.
type ActionType string

const (
	// ActionLatency injects network latency (parameter: latency_ms).
	ActionLatency ActionType = "latency"
	// ActionLoss injects packet loss (parameter: loss_percent).
	ActionLoss ActionType = "loss"
	// ActionIsolateNode isolates a node from its peers (node isolation).
	ActionIsolateNode ActionType = "isolate_node"
)

// KnownActionTypes is the action set accepted by plan validation.
var KnownActionTypes = map[ActionType]struct{}{
	ActionLatency:     {},
	ActionLoss:        {},
	ActionIsolateNode: {},
}

// Action is a single fault injection applied to every selected target.
type Action struct {
	Type   ActionType        `json:"type"`
	Params map[string]string `json:"params,omitempty"`
}

// Selector declaratively resolves the concrete instance set of a plan.
// All non-zero criteria are combined with AND semantics.
type Selector struct {
	Service string            `json:"service,omitempty"`
	Labels  map[string]string `json:"labels,omitempty"`
	AZs     []string          `json:"azs,omitempty"`
	IDs     []string          `json:"ids,omitempty"`
}

// Target is one concrete instance that may receive a fault.
type Target struct {
	ID          string            `json:"id"`
	Service     string            `json:"service"`
	AZ          string            `json:"az"`
	Region      string            `json:"region,omitempty"`
	Labels      map[string]string `json:"labels,omitempty"`
	FaultDomain string            `json:"fault_domain,omitempty"`
}

// Domain returns the shared failure domain of the target. An explicit
// FaultDomain (node, rack, switch, ...) wins; otherwise the service/AZ pair
// is used as a conservative domain key.
func (t Target) Domain() string {
	if t.FaultDomain != "" {
		return t.FaultDomain
	}
	return t.Service + "/az/" + t.AZ
}

// Probe is a steady-state hypothesis check evaluated at a fixed period.
// A nil error means the system is healthy; consecutive failures reaching
// FailureThreshold abort the experiment.
type Probe struct {
	Name             string
	Interval         time.Duration
	Timeout          time.Duration
	FailureThreshold int
	Check            func(context.Context) error
}

// GuardrailConfig holds the hard blast-radius fences evaluated before every
// execution. Violations reject the plan and never touch the injection hook.
type GuardrailConfig struct {
	// MaxBlastRadiusPercent caps affected instances as a percentage of the
	// full catalog population. Must be in (0,100]; the boundary is allowed.
	MaxBlastRadiusPercent float64
	// MaxAZsPerService caps the number of distinct availability zones that
	// may be disrupted for any single service. Zero defaults to 1.
	MaxAZsPerService int
	// ProtectedLabels maps a label key to forbidden values. An empty value
	// list means the mere presence of the key marks the target as protected
	// core infrastructure that can never be selected.
	ProtectedLabels map[string][]string
}

func (g GuardrailConfig) normalized() GuardrailConfig {
	if g.MaxAZsPerService <= 0 {
		g.MaxAZsPerService = 1
	}
	return g
}

func (g GuardrailConfig) validate() error {
	if g.MaxBlastRadiusPercent <= 0 || g.MaxBlastRadiusPercent > 100 {
		return errors.New("chaos: MaxBlastRadiusPercent must be in (0,100]")
	}
	if g.MaxAZsPerService < 0 {
		return errors.New("chaos: MaxAZsPerService must be non-negative")
	}
	return nil
}

// RollbackConfig controls reverse-order, retrying idempotent recovery.
type RollbackConfig struct {
	// Timeout is the strict overall deadline for the entire rollback phase.
	Timeout time.Duration
	// MaxAttempts is the maximum number of Rollback calls per injection,
	// including the first attempt.
	MaxAttempts int
	// BackoffBase is the initial exponential backoff.
	BackoffBase time.Duration
	// BackoffFactor multiplies the wait after each failed attempt.
	BackoffFactor float64
	// BackoffMax caps a single backoff wait.
	BackoffMax time.Duration
}

// EngineConfig is the normalized engine configuration built by Option values.
type EngineConfig struct {
	ProbeInterval time.Duration
	Guardrails    GuardrailConfig
	Rollback      RollbackConfig
	KillSwitch    *KillSwitch
	LedgerSink    io.Writer
	Coordinator   *Coordinator
}

// Plan is a declarative chaos experiment.
type Plan struct {
	// ID is the stable plan identifier used in audit records.
	ID string
	// Name is an optional human-readable label.
	Name string
	// Selector resolves the target population.
	Selector Selector
	// Actions are applied per target in list order. Every (target, action)
	// pair becomes one ordered injection with its own rollback hook.
	Actions []Action
	// Duration is how long faults remain active after injection completes.
	Duration time.Duration
	// Probes are evaluated periodically during the hold phase.
	Probes []Probe
	// KillSwitch is an optional external abort signal channel. Closing it
	// requests an immediate controlled abort and rollback.
	KillSwitch <-chan struct{}
}

// RunStatus is the lifecycle outcome of a Run attempt.
type RunStatus string

const (
	// StatusRejected means a hard fence (validation, guardrail or overlap)
	// blocked execution; no fault was injected.
	StatusRejected RunStatus = "rejected"
	// StatusCompleted means the duration elapsed normally and recovery ran.
	StatusCompleted RunStatus = "completed"
	// StatusAborted means a kill signal or steady-state breach ended the run.
	StatusAborted RunStatus = "aborted"
	// StatusFailed means injection itself failed; applied injections were
	// still recovered in reverse order.
	StatusFailed RunStatus = "failed"
)

// AbortReason explains why a run was aborted before its duration elapsed.
type AbortReason string

const (
	AbortKillSwitch  AbortReason = "kill_switch"
	AbortSteadyState AbortReason = "steady_state_breach"
	AbortContext     AbortReason = "context_canceled"
)

// Sentinel errors for programmatic handling with errors.Is.
var (
	ErrInvalidPlan   = errors.New("chaos: invalid experiment plan")
	ErrNoTargets     = errors.New("chaos: selector resolved no targets")
	ErrUnknownTarget = errors.New("chaos: selector references unknown target id")
	ErrGuardrail     = errors.New("chaos: blast-radius guardrail violation")
	ErrOverlap       = errors.New("chaos: concurrent experiment overlaps target set or fault domain")
	ErrInjection     = errors.New("chaos: injection failed")
	ErrRollback      = errors.New("chaos: rollback did not fully recover all injections")
)

// Guardrail violation codes.
const (
	CodeProtectedLabel = "protected_label"
	CodeBlastRadius    = "blast_radius_exceeded"
	CodeAZSpread       = "az_spread_exceeded"
	CodeNoTargets      = "no_targets"
)

// GuardrailViolation is one structured hard-fence failure.
type GuardrailViolation struct {
	Code    string            `json:"code"`
	Message string            `json:"message"`
	Fields  map[string]string `json:"fields,omitempty"`
}

// GuardrailError aggregates all guardrail violations found for a plan.
type GuardrailError struct {
	Violations []GuardrailViolation `json:"violations"`
}

func (e *GuardrailError) Error() string {
	var b strings.Builder
	b.WriteString(ErrGuardrail.Error())
	for _, violation := range e.Violations {
		b.WriteString("; [")
		b.WriteString(violation.Code)
		b.WriteString("] ")
		b.WriteString(violation.Message)
	}
	return b.String()
}

// Unwrap exposes ErrGuardrail for errors.Is.
func (e *GuardrailError) Unwrap() error { return ErrGuardrail }

// OverlapError describes a coordination-fence conflict with an active run.
type OverlapError struct {
	ActiveRunID        string   `json:"active_run_id"`
	ConflictingTargets []string `json:"conflicting_targets,omitempty"`
	ConflictingDomains []string `json:"conflicting_domains,omitempty"`
}

func (e *OverlapError) Error() string {
	return ErrOverlap.Error() + ": run " + e.ActiveRunID +
		" conflicts on targets " + strings.Join(e.ConflictingTargets, ",") +
		" and domains " + strings.Join(e.ConflictingDomains, ",")
}

// Unwrap exposes ErrOverlap for errors.Is.
func (e *OverlapError) Unwrap() error { return ErrOverlap }

// RollbackError is returned when one or more injections remain dirty after
// all retries and the deadline.
type RollbackError struct {
	Dirty []DirtyEntry `json:"dirty"`
}

func (e *RollbackError) Error() string {
	return ErrRollback.Error() + ": " + itoa(len(e.Dirty)) + " residual dirty target(s)"
}

// Unwrap exposes ErrRollback for errors.Is.
func (e *RollbackError) Unwrap() error { return ErrRollback }

// AppliedInjection is one fault that was successfully injected and therefore
// has a corresponding recovery obligation.
type AppliedInjection struct {
	Seq            int       `json:"seq"`
	Target         Target    `json:"target"`
	Action         Action    `json:"action"`
	IdempotencyKey string    `json:"idempotency_key"`
	AppliedAt      time.Time `json:"applied_at"`
}

// RollbackRecord is the audit record for one injection's recovery attempts.
type RollbackRecord struct {
	Seq            int        `json:"seq"`
	IdempotencyKey string     `json:"idempotency_key"`
	TargetID       string     `json:"target_id"`
	Action         ActionType `json:"action"`
	Attempts       int        `json:"attempts"`
	Success        bool       `json:"success"`
	LastError      string     `json:"last_error,omitempty"`
	RolledBackAt   time.Time  `json:"rolled_back_at,omitempty"`
}

// DirtyEntry is a residual target whose rollback could not be completed.
type DirtyEntry struct {
	RunID          string    `json:"run_id"`
	IdempotencyKey string    `json:"idempotency_key"`
	Target         Target    `json:"target"`
	Action         Action    `json:"action"`
	Attempts       int       `json:"attempts"`
	Reason         string    `json:"reason"`
	RecordedAt     time.Time `json:"recorded_at"`
}

// ProbeObservation is one steady-state probe evaluation.
type ProbeObservation struct {
	Probe               string    `json:"probe"`
	At                  time.Time `json:"at"`
	Healthy             bool      `json:"healthy"`
	ConsecutiveFailures int       `json:"consecutive_failures"`
	Error               string    `json:"error,omitempty"`
}

// RunResult is the complete, auditable outcome of one engine Run.
type RunResult struct {
	RunID             string             `json:"run_id"`
	PlanID            string             `json:"plan_id"`
	Status            RunStatus          `json:"status"`
	AbortReason       AbortReason        `json:"abort_reason,omitempty"`
	StartedAt         time.Time          `json:"started_at"`
	FinishedAt        time.Time          `json:"finished_at"`
	Targets           []Target           `json:"targets"`
	Injections        []AppliedInjection `json:"injections"`
	Rollbacks         []RollbackRecord   `json:"rollbacks"`
	Dirty             []DirtyEntry       `json:"dirty,omitempty"`
	ProbeObservations []ProbeObservation `json:"probe_observations,omitempty"`
	Ledger            *Ledger            `json:"-"`
	Err               error              `json:"-"`
}

func itoa(value int) string {
	if value == 0 {
		return "0"
	}
	negative := value < 0
	if negative {
		value = -value
	}
	var digits [20]byte
	index := len(digits)
	for value > 0 {
		index--
		digits[index] = byte('0' + value%10)
		value /= 10
	}
	if negative {
		index--
		digits[index] = '-'
	}
	return string(digits[index:])
}
