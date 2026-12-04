package saga

import (
	"fmt"
)

// Kind is the semantic marker of a DAG step.
type Kind string

const (
	// KindCompensatable is a normal saga step. Its forward action may commit
	// a side effect and it MUST provide an idempotent compensation action.
	// If the saga aborts before the pivot is crossed, succeeded/uncertain
	// compensatable steps are compensated in reverse topological order.
	KindCompensatable Kind = "Compensatable"

	// KindPivot is the pivot transaction: the point of no return. At most one
	// pivot may lie on any directed path. Once a pivot's forward action has
	// succeeded durably, the saga can never roll back; every downstream step
	// must be KindRetriable and failures are resolved by forward retries only.
	// A pivot that fails before committing triggers compensation of all
	// preceding compensatable steps (the pivot itself is not compensated).
	KindPivot Kind = "Pivot"

	// KindRetriable is a mandatory post-pivot step. Its forward action is
	// retried indefinitely (with the same idempotency key) until it succeeds;
	// it has no compensation action and is never rolled back.
	KindRetriable Kind = "Retriable"
)

// Step is one node of the saga DAG. DependsOn lists the steps that must have
// succeeded (forward phase) before this step is launched.
type Step struct {
	// ID is the unique step identifier within the saga definition.
	ID StepID
	// Kind is one of KindCompensatable, KindPivot, KindRetriable.
	Kind Kind
	// DependsOn are the upstream step IDs (DAG edges dep -> step).
	DependsOn []StepID
	// Name is an optional human-readable label used in diagnostics.
	Name string
}

// Graph is a validated immutable saga DAG.
type Graph struct {
	steps []Step
	byID  map[StepID]*Step
	// topo is a deterministic topological order: every dependency precedes
	// its dependents. Compensation walks this order in reverse.
	topo []StepID
	// successors maps a step ID to the steps that directly depend on it.
	successors map[StepID][]StepID
}

// NewGraph validates the DAG and returns an executable Graph.
//
// Validation rules:
//   - step IDs are unique and non-empty; kinds are known;
//   - every dependency references an existing step;
//   - the dependency graph is acyclic;
//   - no directed path contains more than one Pivot;
//   - every transitive successor of a Pivot is Retriable (the region after
//     the point of no return is forward-only).
func NewGraph(steps ...Step) (*Graph, error) {
	graph := &Graph{
		byID:       make(map[StepID]*Step),
		successors: make(map[StepID][]StepID),
	}

	for i := range steps {
		step := steps[i]
		if step.ID == "" {
			return nil, fmt.Errorf("saga: step at index %d has empty ID", i)
		}
		if _, exists := graph.byID[step.ID]; exists {
			return nil, fmt.Errorf("saga: duplicate step ID %q", step.ID)
		}
		switch step.Kind {
		case KindCompensatable, KindPivot, KindRetriable:
		default:
			return nil, fmt.Errorf("saga: step %q has invalid kind %q", step.ID, step.Kind)
		}
		graph.steps = append(graph.steps, step)
		copy := step
		graph.byID[step.ID] = &copy
	}

	for _, step := range graph.steps {
		seen := make(map[StepID]bool, len(step.DependsOn))
		for _, dep := range step.DependsOn {
			if _, ok := graph.byID[dep]; !ok {
				return nil, fmt.Errorf("saga: step %q depends on unknown step %q", step.ID, dep)
			}
			if seen[dep] {
				continue
			}
			seen[dep] = true
			graph.successors[dep] = append(graph.successors[dep], step.ID)
		}
	}

	order, err := topologicalOrder(graph.steps)
	if err != nil {
		return nil, err
	}
	graph.topo = order

	if err := graph.validatePivots(); err != nil {
		return nil, err
	}
	return graph, nil
}

// Steps returns the graph steps in declaration order.
func (g *Graph) Steps() []Step {
	out := make([]Step, len(g.steps))
	copy(out, g.steps)
	return out
}

// Order returns the deterministic topological order.
func (g *Graph) Order() []StepID {
	out := make([]StepID, len(g.topo))
	copy(out, g.topo)
	return out
}

// Step returns the definition of the given step.
func (g *Graph) Step(id StepID) (*Step, bool) {
	step, ok := g.byID[id]
	return step, ok
}

// Successors returns the direct dependents of id.
func (g *Graph) Successors(id StepID) []StepID {
	out := make([]StepID, len(g.successors[id]))
	copy(out, g.successors[id])
	return out
}

// validatePivots enforces the pivot semantics: at most one pivot per path and
// only Retriable steps downstream of a pivot.
func (g *Graph) validatePivots() error {
	var pivots []StepID
	for _, step := range g.steps {
		if step.Kind == KindPivot {
			pivots = append(pivots, step.ID)
		}
	}

	for _, pivot := range pivots {
		reachable := g.reachable(pivot)
		for _, other := range pivots {
			if other == pivot {
				continue
			}
			if reachable[other] {
				return fmt.Errorf("saga: pivots %q and %q are on the same directed path; each path may contain at most one Pivot", pivot, other)
			}
		}
		for downstream := range reachable {
			step := g.byID[downstream]
			if step.Kind != KindRetriable {
				return fmt.Errorf("saga: step %q is downstream of Pivot %q and is marked %s; steps after the pivot must be Retriable", downstream, pivot, step.Kind)
			}
		}
	}
	return nil
}

// reachable returns the transitive successors of from.
func (g *Graph) reachable(from StepID) map[StepID]bool {
	seen := make(map[StepID]bool)
	stack := append([]StepID(nil), g.successors[from]...)
	for len(stack) > 0 {
		id := stack[len(stack)-1]
		stack = stack[:len(stack)-1]
		if seen[id] {
			continue
		}
		seen[id] = true
		stack = append(stack, g.successors[id]...)
	}
	return seen
}

// topologicalOrder runs Kahn's algorithm. Ties are broken by declaration order
// so the produced order is fully deterministic.
func topologicalOrder(steps []Step) ([]StepID, error) {
	indegree := make(map[StepID]int, len(steps))
	successors := make(map[StepID][]StepID)
	for _, step := range steps {
		indegree[step.ID] += len(step.DependsOn)
		for _, dep := range step.DependsOn {
			successors[dep] = append(successors[dep], step.ID)
		}
	}

	placed := make(map[StepID]bool, len(steps))
	order := make([]StepID, 0, len(steps))
	for len(order) < len(steps) {
		var picked StepID
		for _, step := range steps {
			if placed[step.ID] {
				continue
			}
			if indegree[step.ID] == 0 {
				picked = step.ID
				break
			}
		}
		if picked == "" {
			var cycle []StepID
			for _, step := range steps {
				if !placed[step.ID] {
					cycle = append(cycle, step.ID)
				}
			}
			return nil, fmt.Errorf("saga: dependency cycle detected involving steps %v", cycle)
		}
		placed[picked] = true
		order = append(order, picked)
		for _, successor := range successors[picked] {
			indegree[successor]--
		}
	}
	return order, nil
}
