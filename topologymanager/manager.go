package topologymanager

import (
	"fmt"
	"sort"
	"sync"
)

// ContainerRequest is the input for one container-level topology decision and
// optional exclusive resource reservation.
type ContainerRequest struct {
	ID            string
	PodID         string
	Role          ContainerRole
	ProviderHints []ProviderHints
	Resources     *ResourceRequest
}

// PodRequest is the input for a pod-scope decision.
type PodRequest struct {
	ID                    string
	InitContainers        []ContainerRequest
	Containers            []ContainerRequest
	ProviderHints         []ProviderHints
	IncludeInitContainers bool
}

// TopologyManager is the importable node agent facade. It owns the policy
// coordinator and the exclusive resource ledger.
type TopologyManager struct {
	coordinator *Coordinator
	inventory   *Inventory
	policy      Policy
	scope       Scope

	decisionMu sync.RWMutex
	decisions  map[string]Decision
}

// NewTopologyManager creates a manager with a validated topology and ledger.
func NewTopologyManager(policy Policy, scope Scope, topology Topology) (*TopologyManager, error) {
	coordinator, err := NewCoordinator(policy)
	if err != nil {
		return nil, err
	}
	inventory, err := NewInventory(topology)
	if err != nil {
		return nil, err
	}
	if !scope.Valid() {
		return nil, fmt.Errorf("%w: %q", ErrInvalidScope, scope)
	}
	return &TopologyManager{
		coordinator: coordinator,
		inventory:   inventory,
		policy:      policy,
		scope:       scope,
		decisions:   make(map[string]Decision),
	}, nil
}

// NewTopologyManagerWithInventory creates a manager around an existing ledger.
func NewTopologyManagerWithInventory(policy Policy, scope Scope, inventory *Inventory) (*TopologyManager, error) {
	if inventory == nil {
		return nil, fmt.Errorf("inventory is required")
	}
	coordinator, err := NewCoordinator(policy)
	if err != nil {
		return nil, err
	}
	if !scope.Valid() {
		return nil, fmt.Errorf("%w: %q", ErrInvalidScope, scope)
	}
	return &TopologyManager{
		coordinator: coordinator,
		inventory:   inventory,
		policy:      policy,
		scope:       scope,
		decisions:   make(map[string]Decision),
	}, nil
}

// Coordinator exposes the stateless optimization engine.
func (tm *TopologyManager) Coordinator() *Coordinator { return tm.coordinator }

// Inventory exposes the atomic exclusive resource ledger.
func (tm *TopologyManager) Inventory() *Inventory { return tm.inventory }

// Policy returns the active policy.
func (tm *TopologyManager) Policy() Policy { return tm.policy }

// Scope returns the configured default scope.
func (tm *TopologyManager) Scope() Scope { return tm.scope }

// Evaluate runs the coordinator and stores the decision under scope/target.
func (tm *TopologyManager) Evaluate(scope Scope, targetID string, providers []ProviderHints) (*Decision, error) {
	decision, err := tm.coordinator.Evaluate(scope, targetID, providers)
	if err != nil {
		return nil, err
	}
	key := string(scope) + ":" + targetID
	tm.decisionMu.Lock()
	tm.decisions[key] = *decision
	tm.decisionMu.Unlock()
	return decision, nil
}

// Decision returns a cached decision for scope/target.
func (tm *TopologyManager) Decision(scope Scope, targetID string) (Decision, bool) {
	key := string(scope) + ":" + targetID
	tm.decisionMu.RLock()
	defer tm.decisionMu.RUnlock()
	decision, ok := tm.decisions[key]
	return decision, ok
}

// EvaluateContainer evaluates one container using ScopeContainer.
func (tm *TopologyManager) EvaluateContainer(container ContainerRequest) (*Decision, error) {
	if container.ID == "" {
		return nil, fmt.Errorf("container ID is required")
	}
	return tm.Evaluate(ScopeContainer, container.ID, container.ProviderHints)
}

// EvaluatePod evaluates a pod using ScopePod. When ProviderHints is empty,
// the supplied container groups are flattened into one pod-wide problem.
func (tm *TopologyManager) EvaluatePod(pod PodRequest) (*Decision, error) {
	if pod.ID == "" {
		return nil, fmt.Errorf("pod ID is required")
	}
	providers := pod.ProviderHints
	if len(providers) == 0 {
		groups := make([]ContainerHints, 0, len(pod.Containers)+len(pod.InitContainers))
		for _, container := range pod.Containers {
			groups = append(groups, ContainerHints{
				ContainerID:   container.ID,
				Role:          ContainerRoleRegular,
				ProviderHints: container.ProviderHints,
			})
		}
		if pod.IncludeInitContainers {
			for _, container := range pod.InitContainers {
				groups = append(groups, ContainerHints{
					ContainerID:   container.ID,
					Role:          ContainerRoleInit,
					ProviderHints: container.ProviderHints,
				})
			}
		}
		providers = FlattenContainerHints(groups)
	}
	return tm.Evaluate(ScopePod, pod.ID, providers)
}

// AllocateContainer evaluates the container, enforces policy admission and
// atomically reserves concrete resources when Resources is non-nil.
func (tm *TopologyManager) AllocateContainer(container ContainerRequest) (*Lease, *Decision, error) {
	decision, err := tm.EvaluateContainer(container)
	if err != nil {
		return nil, nil, err
	}
	if !decision.Admitted {
		return nil, decision, &AdmissionError{Decision: decision}
	}
	if container.Resources == nil {
		return nil, decision, nil
	}

	allocationAffinity := decision.Affinity
	if allocationAffinity.IsZero() {
		switch decision.Policy {
		case PolicyNone, PolicyBestEffort:
			// No common NUMA mask exists. These policies still admit the
			// container; let the ledger place resources across the node.
			allocationAffinity = tm.inventory.AllNodeMask()
		default:
			return nil, decision, fmt.Errorf("%w: admitted decision has empty NUMA affinity", ErrTopologyRejected)
		}
	}

	lease, err := tm.inventory.Reserve(container.ID, container.PodID, allocationAffinity, *container.Resources)
	if err != nil {
		return nil, decision, err
	}
	return lease, decision, nil
}

// ReleaseContainer atomically returns a container's exclusive resources.
func (tm *TopologyManager) ReleaseContainer(containerID string) (*Lease, error) {
	return tm.inventory.ReleaseContainer(containerID)
}

// TransferLease moves an InitContainer lease to a reusing application
// container without releasing resources to the shared pool.
func (tm *TopologyManager) TransferLease(fromContainerID, toContainerID string) (*Lease, error) {
	return tm.inventory.TransferLease(fromContainerID, toContainerID)
}

// ReleaseInitAndAllocateApp releases an InitContainer's exclusive lease and
// immediately allocates the application container, preferring the exact CPUs
// and PCIe devices returned by the InitContainer. This models InitContainer
// resource reuse after sequential init completion.
func (tm *TopologyManager) ReleaseInitAndAllocateApp(initID string, app ContainerRequest) (*Lease, *Lease, *Decision, error) {
	initLease, err := tm.inventory.ReleaseContainer(initID)
	if err != nil {
		return nil, nil, nil, err
	}

	if app.Resources != nil {
		app.Resources.PreferredCPUs = appendUniqueInts(app.Resources.PreferredCPUs, initLease.CPUs()...)
		app.Resources.PreferredDevices = appendUniqueStrings(app.Resources.PreferredDevices, initLease.Devices()...)
		if len(app.ProviderHints) == 0 {
			app.ProviderHints = tm.inventory.ProviderHintsForRequest(*app.Resources)
		}
	}

	appLease, decision, err := tm.AllocateContainer(app)
	if err != nil {
		return initLease, nil, decision, err
	}
	return initLease, appLease, decision, nil
}

func appendUniqueInts(values []int, additions ...int) []int {
	seen := make(map[int]struct{}, len(values)+len(additions))
	result := append([]int(nil), values...)
	for _, value := range result {
		seen[value] = struct{}{}
	}
	for _, value := range additions {
		if _, ok := seen[value]; ok {
			continue
		}
		seen[value] = struct{}{}
		result = append(result, value)
	}
	sort.Ints(result)
	return result
}

func appendUniqueStrings(values []string, additions ...string) []string {
	seen := make(map[string]struct{}, len(values)+len(additions))
	result := append([]string(nil), values...)
	for _, value := range result {
		seen[value] = struct{}{}
	}
	for _, value := range additions {
		if _, ok := seen[value]; ok {
			continue
		}
		seen[value] = struct{}{}
		result = append(result, value)
	}
	return result
}
