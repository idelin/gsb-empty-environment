// Package workflow provides a dependency-free DAG workflow execution engine.
//
// The engine models the scheduling semantics needed by DAG controllers:
// conditional branches, explicit predecessor expressions, fan-out/fan-in,
// retries, fail-fast cancellation, and resumable checkpoints.
package workflow

import (
	"context"
	"errors"
	"fmt"
	"strings"
	"time"
)

// NodeState is the externally visible state of a DAG node.
//
// A node is normally in exactly one of these states. Running fan-out groups
// remain Running until every expanded child has reached a terminal state.
type NodeState string

const (
	StatePending   NodeState = "Pending"
	StateRunning   NodeState = "Running"
	StateSucceeded NodeState = "Succeeded"
	StateFailed    NodeState = "Failed"
	StateSkipped   NodeState = "Skipped"
	StateOmitted   NodeState = "Omitted"
)

// NodeStatus and Status are compatibility aliases for NodeState.
type NodeStatus = NodeState
type Status = NodeState

// Long-form state constants are useful when callers prefer names that include
// the Node prefix.
const (
	NodePending   NodeState = StatePending
	NodeRunning   NodeState = StateRunning
	NodeSucceeded NodeState = StateSucceeded
	NodeFailed    NodeState = StateFailed
	NodeSkipped   NodeState = StateSkipped
	NodeOmitted   NodeState = StateOmitted
)

// Short state constants are provided for convenient state comparisons.
const (
	Pending   = StatePending
	Running   = StateRunning
	Succeeded = StateSucceeded
	Failed    = StateFailed
	Skipped   = StateSkipped
	Omitted   = StateOmitted
)

// Terminal reports whether a state can no longer change during a run.
func (s NodeState) Terminal() bool {
	switch s {
	case StateSucceeded, StateFailed, StateSkipped, StateOmitted:
		return true
	default:
		return false
	}
}

// Valid reports whether s is one of the six public node states.
func (s NodeState) Valid() bool {
	switch s {
	case StatePending, StateRunning, StateSucceeded, StateFailed, StateSkipped, StateOmitted:
		return true
	default:
		return false
	}
}

// RetryPolicy defines node-level retry and exponential backoff behavior.
//
// MaxAttempts includes the initial attempt. Retries is the number of retries
// after the initial attempt; MaxRetries is an alias for Retries. MaxAttempts
// takes precedence when multiple fields are set.
// Backoff is the delay before the first retry. A Factor greater than one
// multiplies the delay after every retry; MaxBackoff caps the delay.
type RetryPolicy struct {
	MaxAttempts   int           `json:"maxAttempts,omitempty"`
	Retries       int           `json:"retries,omitempty"`
	MaxRetries    int           `json:"maxRetries,omitempty"`
	Backoff       time.Duration `json:"backoff,omitempty"`
	Factor        float64       `json:"factor,omitempty"`
	BackoffFactor float64       `json:"backoffFactor,omitempty"`
	MaxBackoff    time.Duration `json:"maxBackoff,omitempty"`
}

// RetryStrategy is a compatibility alias for RetryPolicy.
type RetryStrategy = RetryPolicy

func (p *RetryPolicy) maxAttempts() int {
	if p == nil {
		return 1
	}
	if p.MaxAttempts > 0 {
		return p.MaxAttempts
	}
	if p.Retries > 0 {
		return p.Retries + 1
	}
	if p.MaxRetries > 0 {
		return p.MaxRetries + 1
	}
	return 1
}

func (p *RetryPolicy) delayAfter(attempt int) time.Duration {
	if p == nil || p.Backoff <= 0 || attempt < 1 {
		return 0
	}
	delay := p.Backoff
	factor := p.Factor
	if factor <= 0 {
		factor = p.BackoffFactor
	}
	if factor <= 0 {
		factor = 1
	}
	for i := 1; i < attempt; i++ {
		next := time.Duration(float64(delay) * factor)
		if next <= delay { // overflow or a factor that does not grow
			next = delay
		}
		delay = next
		if p.MaxBackoff > 0 && delay >= p.MaxBackoff {
			return p.MaxBackoff
		}
	}
	if p.MaxBackoff > 0 && delay > p.MaxBackoff {
		return p.MaxBackoff
	}
	return delay
}

// ContinueOn tolerates a failed task. A tolerated failure leaves the node in
// Succeeded state so ordinary downstream dependencies can proceed, while the
// failure is still retained in the node result for observability.
type ContinueOn struct {
	Failed bool `json:"failed,omitempty"`
	Error  bool `json:"error,omitempty"`
}

func (c *ContinueOn) toleratesFailure() bool {
	return c != nil && (c.Failed || c.Error)
}

// Template is the optional static declaration used to validate node template
// references. Execution itself is delegated to an Executor.
type Template struct {
	Name       string                 `json:"name"`
	Parameters map[string]interface{} `json:"parameters,omitempty"`
}

// Node describes one DAG node. A node using WithParam is a fan-out group:
// after its predecessors finish, the expression is evaluated and the returned
// JSON array is expanded into child task instances.
type Node struct {
	Name string `json:"name,omitempty"`
	ID   string `json:"id,omitempty"`

	// Dependencies are the direct predecessor nodes. Deps and DependsOn are
	// accepted aliases. They are merged during normalization.
	Dependencies []string `json:"dependencies,omitempty"`
	Deps         []string `json:"deps,omitempty"`
	DependsOn    []string `json:"dependsOn,omitempty"`

	// DependencyExpression is an optional predecessor gate such as
	// "A.Succeeded && (B.Succeeded || B.Skipped)". It is evaluated only when
	// every direct dependency is terminal. A Failed or Omitted direct
	// dependency must be accepted explicitly by the expression.
	DependencyExpression string `json:"dependencyExpression,omitempty"`
	DependsExpression    string `json:"dependsExpression,omitempty"`
	DependsOnExpression  string `json:"dependsOnExpression,omitempty"`

	// When is evaluated before dispatch. A false condition sets the node to
	// Skipped, which is intentionally distinct from Omitted.
	When      string `json:"when,omitempty"`
	Condition string `json:"condition,omitempty"`

	// WithParam evaluates to a JSON array (or a value convertible to one).
	// An empty array skips the whole fan-out group and unlocks fan-in
	// downstream nodes without leaving them Pending forever.
	WithParam string `json:"withParam,omitempty"`

	ContinueOn    *ContinueOn  `json:"continueOn,omitempty"`
	Retry         *RetryPolicy `json:"retry,omitempty"`
	RetryPolicy   *RetryPolicy `json:"retryPolicy,omitempty"`
	RetryStrategy *RetryPolicy `json:"retryStrategy,omitempty"`

	// Template names an optional declared template. Parameters and Arguments
	// are passed to the executor. Their string values are checked for
	// references to undeclared workflow parameters.
	Template   string            `json:"template,omitempty"`
	Parameters map[string]string `json:"parameters,omitempty"`
	Arguments  map[string]string `json:"arguments,omitempty"`
}

func (n Node) canonicalName() string {
	if strings.TrimSpace(n.Name) != "" {
		return strings.TrimSpace(n.Name)
	}
	return strings.TrimSpace(n.ID)
}

func (n Node) canonicalDependencies() []string {
	out := make([]string, 0, len(n.Dependencies)+len(n.Deps)+len(n.DependsOn))
	out = append(out, n.Dependencies...)
	out = append(out, n.Deps...)
	out = append(out, n.DependsOn...)
	for i := range out {
		out[i] = strings.TrimSpace(out[i])
	}
	return out
}

func (n Node) canonicalExpression() string {
	switch {
	case strings.TrimSpace(n.DependencyExpression) != "":
		return strings.TrimSpace(n.DependencyExpression)
	case strings.TrimSpace(n.DependsExpression) != "":
		return strings.TrimSpace(n.DependsExpression)
	default:
		return strings.TrimSpace(n.DependsOnExpression)
	}
}

func (n Node) canonicalWhen() string {
	if strings.TrimSpace(n.When) != "" {
		return strings.TrimSpace(n.When)
	}
	return strings.TrimSpace(n.Condition)
}

func (n Node) retryPolicy() *RetryPolicy {
	if n.RetryPolicy != nil {
		return n.RetryPolicy
	}
	if n.RetryStrategy != nil {
		return n.RetryStrategy
	}
	return n.Retry
}

// Workflow is an immutable scheduling specification. The engine normalizes a
// deep-enough copy before use, so callers can keep a canonical source spec.
type Workflow struct {
	Name        string                 `json:"name,omitempty"`
	Nodes       []Node                 `json:"nodes"`
	FailFast    bool                   `json:"failFast,omitempty"`
	Parallelism int                    `json:"parallelism,omitempty"`
	Parameters  map[string]interface{} `json:"parameters,omitempty"`
	Templates   map[string]Template    `json:"templates,omitempty"`
}

// DAG and WorkflowSpec are compatibility aliases for Workflow.
type DAG = Workflow
type WorkflowSpec = Workflow

// Task is passed to an Executor. Node is a normalized copy owned by the engine
// and must not be mutated. For a fan-out task, Item and ItemIndex identify the
// child instance.
type Task struct {
	WorkflowName string
	Name         string
	NodeName     string
	InstanceName string
	Node         Node
	Item         interface{}
	Value        interface{}
	Index        int
	ItemIndex    int
	ItemCount    int
	Attempt      int
	MaxAttempts  int

	DependencyOutputs map[string]interface{}
	Outputs           map[string]interface{}
	Parameters        map[string]interface{}
}

// Executor executes one task attempt. Returning an error fails the attempt.
// Context cancellation is an explicit controller signal and should be honored.
type Executor interface {
	Execute(context.Context, Task) (interface{}, error)
}

// ExecutorFunc adapts a function to Executor.
type ExecutorFunc func(context.Context, Task) (interface{}, error)

func (f ExecutorFunc) Execute(ctx context.Context, task Task) (interface{}, error) {
	return f(ctx, task)
}

// ExecutionError is returned when the DAG reaches a failed terminal state.
// Aborted is true when failFast stopped the remainder of the DAG.
type ExecutionError struct {
	Failed  []string `json:"failed"`
	Aborted bool     `json:"aborted,omitempty"`
}

func (e *ExecutionError) Error() string {
	if e == nil {
		return "<nil>"
	}
	if e.Aborted {
		return fmt.Sprintf("workflow failed (failFast aborted): %s", strings.Join(e.Failed, ", "))
	}
	return fmt.Sprintf("workflow failed: %s", strings.Join(e.Failed, ", "))
}

// ErrDeadlock indicates that the scheduler found a non-terminal node that
// could neither be dispatched nor resolved. A correct DAG should never hit it.
var ErrDeadlock = errors.New("workflow scheduler deadlock")

// NodeResult is a stable observation of a node after it reaches a terminal
// state. FanOut contains child instance details for a fan-out group.
type NodeResult struct {
	Name             string         `json:"name"`
	State            NodeState      `json:"state"`
	Output           interface{}    `json:"output,omitempty"`
	Error            string         `json:"error,omitempty"`
	Attempts         int            `json:"attempts,omitempty"`
	ToleratedFailure bool           `json:"toleratedFailure,omitempty"`
	FanOut           []FanOutResult `json:"fanOut,omitempty"`
}

// FanOutResult describes one dynamically expanded child instance.
type FanOutResult struct {
	Index            int         `json:"index"`
	Item             interface{} `json:"item,omitempty"`
	State            NodeState   `json:"state"`
	Output           interface{} `json:"output,omitempty"`
	Error            string      `json:"error,omitempty"`
	Attempts         int         `json:"attempts,omitempty"`
	ToleratedFailure bool        `json:"toleratedFailure,omitempty"`
}

// Option configures an Engine without changing the Workflow specification.
type Option func(*engineOptions)

type engineOptions struct {
	parallelism *int
	failFast    *bool
}

// WithParallelism overrides Workflow.Parallelism for this engine.
func WithParallelism(n int) Option {
	return func(o *engineOptions) {
		o.parallelism = &n
	}
}

// WithFailFast overrides Workflow.FailFast for this engine.
func WithFailFast(enabled bool) Option {
	return func(o *engineOptions) {
		o.failFast = &enabled
	}
}

func normalizedWorkflow(w *Workflow) (*Workflow, error) {
	if w == nil {
		return nil, errors.New("workflow is nil")
	}
	out := &Workflow{
		Name:        w.Name,
		FailFast:    w.FailFast,
		Parallelism: w.Parallelism,
	}
	if w.Parameters != nil {
		out.Parameters = make(map[string]interface{}, len(w.Parameters))
		for k, v := range w.Parameters {
			out.Parameters[k] = v
		}
	}
	if w.Templates != nil {
		out.Templates = make(map[string]Template, len(w.Templates))
		for k, v := range w.Templates {
			out.Templates[k] = v
		}
	}
	out.Nodes = make([]Node, len(w.Nodes))
	for i, node := range w.Nodes {
		out.Nodes[i] = cloneNode(node)
	}
	inferMissingDependencies(out)
	return out, nil
}

func inferMissingDependencies(w *Workflow) {
	if len(w.Nodes) == 0 {
		return
	}
	names := make(map[string]struct{}, len(w.Nodes))
	for _, node := range w.Nodes {
		if node.Name != "" {
			names[node.Name] = struct{}{}
		}
	}
	for i := range w.Nodes {
		node := &w.Nodes[i]
		if len(node.Dependencies) > 0 {
			continue
		}
		var inferred []string
		if node.DependencyExpression != "" {
			if expression, err := ParseExpression(node.DependencyExpression); err == nil {
				inferred = append(inferred, expressionNodeNames(expression, names)...)
			}
		}
		if len(inferred) == 0 && node.When != "" {
			if expression, err := ParseExpression(node.When); err == nil {
				inferred = append(inferred, expressionNodeNames(expression, names)...)
			}
		}
		if len(inferred) == 0 && node.WithParam != "" && !strings.HasPrefix(strings.TrimSpace(node.WithParam), "[") {
			if expression, err := ParseExpression(node.WithParam); err == nil {
				inferred = append(inferred, expressionNodeNames(expression, names)...)
			}
		}
		if len(inferred) > 0 {
			node.Dependencies = inferred
		}
	}
}

func expressionNodeNames(expression *Expression, known map[string]struct{}) []string {
	seen := make(map[string]struct{})
	out := make([]string, 0)
	for _, reference := range expression.References() {
		segments, err := splitExpressionPath(reference)
		if err != nil || len(segments) == 0 {
			continue
		}
		if segments[0] == "tasks" || segments[0] == "steps" {
			if len(segments) < 2 {
				continue
			}
			segments = segments[1:]
		}
		if _, isNode := known[segments[0]]; !isNode {
			continue
		}
		if _, duplicate := seen[segments[0]]; duplicate {
			continue
		}
		seen[segments[0]] = struct{}{}
		out = append(out, segments[0])
	}
	return out
}

func cloneNode(n Node) Node {
	clone := n
	clone.Name = n.canonicalName()
	clone.ID = ""
	clone.Dependencies = append([]string(nil), n.canonicalDependencies()...)
	clone.Deps = nil
	clone.DependsOn = nil
	clone.DependencyExpression = n.canonicalExpression()
	clone.DependsExpression = ""
	clone.DependsOnExpression = ""
	clone.When = n.canonicalWhen()
	clone.Condition = ""
	clone.Retry = nil
	clone.RetryPolicy = cloneRetry(n.RetryPolicy)
	clone.RetryStrategy = cloneRetry(n.RetryStrategy)
	if clone.RetryPolicy == nil && clone.RetryStrategy == nil {
		clone.Retry = cloneRetry(n.Retry)
	}
	if n.ContinueOn != nil {
		c := *n.ContinueOn
		clone.ContinueOn = &c
	}
	if n.Parameters != nil {
		clone.Parameters = make(map[string]string, len(n.Parameters))
		for k, v := range n.Parameters {
			clone.Parameters[k] = v
		}
	}
	if n.Arguments != nil {
		clone.Arguments = make(map[string]string, len(n.Arguments))
		for k, v := range n.Arguments {
			clone.Arguments[k] = v
		}
	}
	return clone
}

func cloneRetry(p *RetryPolicy) *RetryPolicy {
	if p == nil {
		return nil
	}
	clone := *p
	return &clone
}
