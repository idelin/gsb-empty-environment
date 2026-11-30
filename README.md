# DAG Workflow Engine

Zero-external-dependency Go package for deterministic DAG workflow control
planes. It implements the scheduling semantics used by systems such as Argo
Workflows:

- static DAG validation (cycles, dangling dependencies, expression references,
  template parameters);
- six node states with precise `Skipped` versus `Omitted` propagation;
- explicit predecessor expressions and `when` conditions;
- runtime `withParam` fan-out and fan-in, including empty-list handling;
- global `parallelism`, node retries with exponential backoff, and
  `continueOn.failed`;
- `failFast` cancellation with no further dispatch;
- JSON `Snapshot` / `Resume` checkpoints that do not re-run terminal nodes.

The module has no non-standard-library dependencies.

## Quick start

```go
package main

import (
	"context"
	"fmt"

	workflow "prescreen.local/ps-2d02c46368"
)

func main() {
	spec := &workflow.Workflow{
		Name:        "pipeline",
		Parallelism: 4,
		Nodes: []workflow.Node{
			{Name: "build"},
			{
				Name:         "test",
				Dependencies: []string{"build"},
				When:         "build.outputs.result == ok",
			},
			{
				Name:                 "deploy",
				Dependencies:         []string{"build", "test"},
				DependencyExpression: "build.Succeeded && (test.Succeeded || test.Skipped)",
			},
		},
	}

	executor := workflow.ExecutorFunc(func(ctx context.Context, task workflow.Task) (interface{}, error) {
		switch task.NodeName {
		case "build":
			return "ok", nil
		default:
			return task.NodeName + " complete", nil
		}
	})

	engine, err := workflow.New(spec, executor)
	if err != nil {
		panic(err)
	}
	if err := engine.Run(context.Background()); err != nil {
		panic(err)
	}
	fmt.Printf("deploy: %s\n", engine.State("deploy"))
}
```

`NodeName`, `InstanceName`, `Item`, `ItemIndex`, `ItemCount`, `Attempt`,
`DependencyOutputs`, `Outputs`, and `Parameters` are available to executors.
The executor can be a `workflow.Executor`, a `workflow.ExecutorFunc`, or a
`func(context.Context, workflow.Task) (interface{}, error)`.

## Node states

`NodeState` has exactly the six externally visible states:

| State | Meaning |
| --- | --- |
| `Pending` | Not dispatched yet. |
| `Running` | Running, including a fan-out group with active children. |
| `Succeeded` | Finished successfully, or a tolerated failure under `continueOn.failed`. |
| `Failed` | All retries were exhausted and the failure was not tolerated. |
| `Skipped` | `when` evaluated false, or an empty `withParam` group. |
| `Omitted` | Never ran because a predecessor failed/was omitted, or `failFast` stopped the DAG. |

`Skipped` is a valid normal outcome and satisfies default downstream
dependencies. `Omitted` is a failure-propagation state and does not silently
become success.

## Dependency and condition expressions

Without `DependencyExpression`, a node becomes ready only when every direct
dependency is `Succeeded` or `Skipped`. A `Failed` or `Omitted` dependency
omits the node, and omission propagates through ordinary dependencies.
If `Dependencies` is omitted, direct node references in the gate, `when`, or
`withParam` expression are inferred before validation.

An explicit expression is evaluated after all direct dependencies become
terminal:

```go
workflow.Node{
	Name:                 "join",
	Dependencies:         []string{"A", "B"},
	DependencyExpression: "A.Succeeded && (B.Succeeded || B.Skipped)",
}
```

Supported syntax includes `A.Succeeded`, `tasks.A.Succeeded`, `&&`, `||`, `!`,
parentheses, equality/comparison operators, quoted strings, numbers, booleans,
and dotted output/parameter paths. `when` uses the same evaluator.

For a `Failed` or `Omitted` direct dependency, the expression must accept that
exact state explicitly. For example, `A.Succeeded || B.Skipped` runs when `A`
succeeds and `B` is skipped; it does not turn a `B.Omitted` into a skipped
branch unless the expression accepts `B.Omitted` (or negates `B.Succeeded`).
This prevents an OR from hiding an upstream omission as a false success.

## Fan-out and fan-in

`WithParam` is evaluated after predecessors complete. It must produce a JSON
array. Values may come from output paths, JSON array strings, or a literal JSON
array:

```go
workflow.Node{
	Name:         "process",
	Dependencies: []string{"discover"},
	WithParam:    "discover.outputs.items", // e.g. []interface{}{"a", "b", "c"}
}
```

The group is expanded atomically into child instances. The global
`parallelism` limit applies to all running task instances. An empty array (or
nil) sets the whole group to `Skipped`; downstream fan-in nodes are unlocked
immediately and do not wait forever. Each child is retried independently and
the group output is the list of child outputs. Node results expose per-child
states through `NodeResult.FanOut`.

Typical fan-in:

```go
DependencyExpression: "process.Succeeded || process.Skipped"
```

## Retries and tolerated failures

```go
Retry: &workflow.RetryPolicy{
	MaxAttempts: 4,
	Backoff:     100 * time.Millisecond,
	Factor:      2,
	MaxBackoff:  2 * time.Second,
},
ContinueOn: &workflow.ContinueOn{Failed: true},
```

`MaxAttempts` includes the initial attempt. `Retries` is an alternative field
meaning retries after the initial attempt. `continueOn.failed` leaves the node
in `Succeeded` state for scheduling purposes while retaining the failure in
`NodeResult.Error` and `NodeResult.ToleratedFailure`.

## failFast

When an untolerated failure occurs and `FailFast` is true, the engine:

1. stops dispatching pending nodes;
2. cancels contexts of in-flight tasks;
3. marks nonterminal nodes `Omitted`;
4. returns an `*workflow.ExecutionError` with `Aborted: true`.

An executor should honor context cancellation. `Run` returns promptly after
delivering cancellation signals.

## Checkpoints

```go
snapshot := engine.Snapshot()
data, err := json.Marshal(snapshot)

restored, err := workflow.ResumeBytes(spec, executor, data)
err = restored.Run(context.Background())
```

`Snapshot` is safe to call while `Run` is active and copies all node, fan-out,
attempt, output, and tolerated-failure state. `Resume` (or `Engine.Resume`)
normalizes `Running` tasks to retryable `Pending` state while preserving
`Succeeded`, `Skipped`, `Failed`, and `Omitted` nodes. Partially completed
fan-out groups resume only their unfinished children. Terminal checkpoints
(including fail-fast abort checkpoints) restore to the same terminal result
without dispatching work.

## Validation

```go
if err := workflow.Validate(spec); err != nil {
	// err is *workflow.ValidationError with field-level issues
}
```

Validation rejects duplicate or empty node names, dangling or duplicate
dependencies, cycles, malformed expressions, references to unknown nodes,
references outside a node's ancestor set, undeclared `params.*` /
`workflow.parameters.*` placeholders, unknown templates, and template argument
names not declared by the referenced template. `TopologicalOrder` returns the
same deterministic order used by dispatch.

## Tests

```sh
go test -race ./...
```

The suite covers diamond `Skipped` versus `Omitted` propagation, empty
`withParam`, retries, `continueOn.failed`, fail-fast cancellation, terminal
checkpoint restore, and multi-round interrupted checkpoint resume idempotence.
