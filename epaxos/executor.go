package epaxos

import (
	"fmt"
	"sort"
	"sync"
)

// OrderKey is the deterministic total-order tie breaker inside an SCC.
type OrderKey struct {
	Seq      uint64
	Instance InstanceID
}

// CompareOrderKey orders by Seq first and then InstanceID.
func CompareOrderKey(a, b OrderKey) int {
	if a.Seq != b.Seq {
		if a.Seq < b.Seq {
			return -1
		}
		return 1
	}
	return CompareInstanceID(a.Instance, b.Instance)
}

// ExecutionPlan is the globally unique order computed from committed records.
type ExecutionPlan struct {
	Order []InstanceID
	SCCs  [][]InstanceID
}

// StateMachine is the replicated application state. Implementations must be
// deterministic: applying the same Command sequence must yield the same state.
type StateMachine interface {
	ApplyCommand(command *Command) error
}

// StateMachineFunc adapts a function to StateMachine.
type StateMachineFunc func(command *Command) error

// ApplyCommand implements StateMachine.
func (f StateMachineFunc) ApplyCommand(command *Command) error {
	return f(command)
}

// Executor applies a deterministic plan exactly once per instance and command.
type Executor struct {
	mu               sync.Mutex
	machine          StateMachine
	appliedInstances map[InstanceID]struct{}
	appliedCommands  map[string]struct{}
	appliedOrder     []InstanceID
	commandOrder     []string
}

// NewExecutor creates an executor for a state machine.
func NewExecutor(machine StateMachine) *Executor {
	return &Executor{
		machine:          machine,
		appliedInstances: make(map[InstanceID]struct{}),
		appliedCommands:  make(map[string]struct{}),
	}
}

// ApplyPlan applies every not-yet-applied instance in plan.Order.
// Instance IDs and non-empty Command.ID values provide duplicate suppression.
func (e *Executor) ApplyPlan(plan ExecutionPlan, records map[InstanceID]*InstanceView) error {
	e.mu.Lock()
	defer e.mu.Unlock()

	for _, instance := range plan.Order {
		if _, applied := e.appliedInstances[instance]; applied {
			continue
		}
		record, ok := records[instance]
		if !ok || record.Command == nil {
			return fmt.Errorf("%w: %s", ErrMissingCommand, instance)
		}

		if record.Command.ID != "" {
			if _, duplicate := e.appliedCommands[record.Command.ID]; duplicate {
				e.appliedInstances[instance] = struct{}{}
				continue
			}
		}

		if err := e.machine.ApplyCommand(record.Command); err != nil {
			return fmt.Errorf("epaxos: apply %s: %w", instance, err)
		}

		e.appliedInstances[instance] = struct{}{}
		e.appliedOrder = append(e.appliedOrder, instance)
		if record.Command.ID != "" {
			e.appliedCommands[record.Command.ID] = struct{}{}
			e.commandOrder = append(e.commandOrder, record.Command.ID)
		}
	}
	return nil
}

// AppliedInstances returns instance IDs in actual application order.
func (e *Executor) AppliedInstances() []InstanceID {
	e.mu.Lock()
	defer e.mu.Unlock()
	return append([]InstanceID(nil), e.appliedOrder...)
}

// AppliedCommandIDs returns command IDs in actual application order.
func (e *Executor) AppliedCommandIDs() []string {
	e.mu.Lock()
	defer e.mu.Unlock()
	return append([]string(nil), e.commandOrder...)
}

// PlanCommitted builds the Tarjan SCC graph and returns the deterministic
// global execution order.
//
// Dependency edges are stored as command -> dependency. Tarjan finds cycles.
// The SCC condensation is then topologically ordered so dependency SCCs execute
// before dependent SCCs (the EPaxos "reverse topological order" on this edge
// orientation). Inside each SCC, commands are sorted by (Seq, InstanceID).
func PlanCommitted(records []*InstanceView) (ExecutionPlan, error) {
	plan := ExecutionPlan{Order: make([]InstanceID, 0, len(records)), SCCs: make([][]InstanceID, 0)}
	if len(records) == 0 {
		return plan, nil
	}

	byID := make(map[InstanceID]*InstanceView, len(records))
	nodes := make([]InstanceID, 0, len(records))
	for _, record := range records {
		if record == nil {
			continue
		}
		if _, exists := byID[record.ID]; exists {
			continue
		}
		byID[record.ID] = record
		nodes = append(nodes, record.ID)
	}
	sort.Slice(nodes, func(i, j int) bool { return CompareInstanceID(nodes[i], nodes[j]) < 0 })

	dependsOn := make(map[InstanceID][]InstanceID, len(nodes))
	for _, instance := range nodes {
		record := byID[instance]
		dependencies := NormalizeAttributes(record.Attrs).Deps
		for _, dependency := range dependencies {
			if _, known := byID[dependency]; !known {
				return plan, fmt.Errorf("%w: %s depends on %s", ErrMissingDependency, instance, dependency)
			}
			dependsOn[instance] = append(dependsOn[instance], dependency)
		}
		sort.Slice(dependsOn[instance], func(i, j int) bool {
			return CompareInstanceID(dependsOn[instance][i], dependsOn[instance][j]) < 0
		})
	}

	tarjanSCCs := TarjanSCC(nodes, dependsOn)
	sccOf := make(map[InstanceID]int, len(nodes))
	components := make([][]InstanceID, len(tarjanSCCs))
	componentKeys := make([]OrderKey, len(tarjanSCCs))
	for componentIndex, component := range tarjanSCCs {
		members := append([]InstanceID(nil), component...)
		sort.Slice(members, func(i, j int) bool {
			return CompareOrderKey(orderKey(byID[members[i]]), orderKey(byID[members[j]])) < 0
		})
		components[componentIndex] = members
		componentKeys[componentIndex] = orderKey(byID[members[0]])
		for _, member := range members {
			sccOf[member] = componentIndex
		}
	}

	precedence := make([][]int, len(components))
	indegree := make([]int, len(components))
	edgeSeen := make(map[[2]int]struct{})
	for _, instance := range nodes {
		for _, dependency := range dependsOn[instance] {
			dependencyComponent := sccOf[dependency]
			dependentComponent := sccOf[instance]
			if dependencyComponent == dependentComponent {
				continue
			}
			edge := [2]int{dependencyComponent, dependentComponent}
			if _, ok := edgeSeen[edge]; ok {
				continue
			}
			edgeSeen[edge] = struct{}{}
			precedence[dependencyComponent] = append(precedence[dependencyComponent], dependentComponent)
			indegree[dependentComponent]++
		}
	}
	for component := range precedence {
		sort.Ints(precedence[component])
	}

	processed := 0
	processedComponent := make([]bool, len(components))
	for processed < len(components) {
		chosen := -1
		for component := 0; component < len(components); component++ {
			if processedComponent[component] || indegree[component] != 0 {
				continue
			}
			if chosen == -1 || CompareOrderKey(componentKeys[component], componentKeys[chosen]) < 0 {
				chosen = component
			}
		}
		if chosen == -1 {
			return plan, fmt.Errorf("epaxos: Tarjan condensation contains an unexpected cycle")
		}

		processedComponent[chosen] = true
		processed++
		orderedComponent := append([]InstanceID(nil), components[chosen]...)
		plan.SCCs = append(plan.SCCs, orderedComponent)
		plan.Order = append(plan.Order, orderedComponent...)

		for _, next := range precedence[chosen] {
			indegree[next]--
		}
	}

	return plan, nil
}

func orderKey(record *InstanceView) OrderKey {
	return OrderKey{Seq: record.Attrs.Seq, Instance: record.ID}
}

// ExecuteCommitted plans and applies all committed records on this node.
func (n *Node) ExecuteCommitted() (*ExecutionPlan, error) {
	records := n.CommittedRecords()
	plan, err := PlanCommitted(records)
	if err != nil {
		return &plan, err
	}

	n.mu.RLock()
	executor := n.executor
	n.mu.RUnlock()
	if executor == nil {
		return &plan, nil
	}

	recordsByID := make(map[InstanceID]*InstanceView, len(records))
	for _, record := range records {
		recordsByID[record.ID] = record
	}
	if err := executor.ApplyPlan(plan, recordsByID); err != nil {
		return &plan, err
	}
	return &plan, nil
}
