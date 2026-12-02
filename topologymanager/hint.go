package topologymanager

import (
	"errors"
	"fmt"
	"strings"
)

// Policy is the node topology admission policy.
type Policy string

const (
	// PolicyNone performs no topology enforcement. The coordinator still
	// computes the advisory optimum so callers can inspect alignment.
	PolicyNone Policy = "none"

	// PolicyBestEffort chooses the narrowest feasible merged hint and admits
	// even when the result is non-Preferred or spans multiple nodes.
	PolicyBestEffort Policy = "best-effort"

	// PolicyRestricted only admits a Preferred merged combination.
	PolicyRestricted Policy = "restricted"

	// PolicySingleNUMANode only admits a combination whose merged mask is
	// exactly one NUMA node.
	PolicySingleNUMANode Policy = "single-numa-node"

	// PolicySingleNumaNode is a spelling alias for PolicySingleNUMANode.
	PolicySingleNumaNode Policy = PolicySingleNUMANode
)

var (
	// ErrInvalidPolicy is returned for an unknown topology policy.
	ErrInvalidPolicy = errors.New("invalid topology policy")
	// ErrInvalidScope is returned for an unknown topology scope.
	ErrInvalidScope = errors.New("invalid topology scope")
	// ErrTopologyRejected marks a policy rejection.
	ErrTopologyRejected = errors.New("topology admission rejected")
)

// ParsePolicy parses a policy name case-insensitively.
func ParsePolicy(raw string) (Policy, error) {
	policy := Policy(strings.ToLower(strings.TrimSpace(raw)))
	switch policy {
	case PolicyNone, PolicyBestEffort, PolicyRestricted, PolicySingleNUMANode:
		return policy, nil
	default:
		return "", fmt.Errorf("%w: %q", ErrInvalidPolicy, raw)
	}
}

// Valid reports whether the policy is supported.
func (p Policy) Valid() bool {
	switch p {
	case PolicyNone, PolicyBestEffort, PolicyRestricted, PolicySingleNUMANode:
		return true
	default:
		return false
	}
}

// Scope determines whether hints are evaluated per container or for a whole
// pod as one alignment domain.
type Scope string

const (
	// ScopeContainer evaluates each container independently.
	ScopeContainer Scope = "container"

	// ScopePod evaluates all supplied container/provider dimensions as one
	// pod-wide Cartesian alignment problem.
	ScopePod Scope = "pod"

	// ScopeContainerLevel is an explicit alias for ScopeContainer.
	ScopeContainerLevel Scope = ScopeContainer
	// ScopePodLevel is an explicit alias for ScopePod.
	ScopePodLevel Scope = ScopePod
)

// ParseScope parses a scope name case-insensitively.
func ParseScope(raw string) (Scope, error) {
	scope := Scope(strings.ToLower(strings.TrimSpace(raw)))
	switch scope {
	case ScopeContainer, ScopePod:
		return scope, nil
	default:
		return "", fmt.Errorf("%w: %q", ErrInvalidScope, raw)
	}
}

// Valid reports whether the scope is supported.
func (s Scope) Valid() bool {
	return s == ScopeContainer || s == ScopePod
}

// ResourceClass identifies a hint provider or PCIe device class.
type ResourceClass string

const (
	ResourceCPU       ResourceClass = "cpu"
	ResourceMemory    ResourceClass = "memory"
	ResourceHugePages ResourceClass = "hugepages"
	ResourcePCIe      ResourceClass = "pcie"
	ResourceGPU       ResourceClass = "gpu"
	ResourceNIC       ResourceClass = "nic"
)

// Hint is one topology suggestion from a resource provider.
type Hint struct {
	// NUMANodeAffinity is the bitmask of NUMA nodes that can satisfy the
	// provider request for this hint.
	NUMANodeAffinity Mask `json:"NUMANodeAffinity"`

	// Preferred marks the provider's preferred feasible choice.
	Preferred bool `json:"Preferred"`
}

// TopologyHint is the Kubernetes-style name for Hint.
type TopologyHint = Hint

// ProviderHints is the complete hint list reported by one provider.
type ProviderHints struct {
	// ProviderID uniquely identifies a CPU, memory or PCIe device provider.
	ProviderID string `json:"providerID"`

	// ResourceClass is the managed resource class.
	ResourceClass ResourceClass `json:"resourceClass"`

	// Hints is the provider's ordered topology hint list.
	Hints []Hint `json:"hints"`
}

// HintProvider is implemented by components that can report topology hints.
type HintProvider interface {
	ProviderID() string
	ResourceClass() ResourceClass
	TopologyHints() []Hint
}

// StaticHintProvider is a HintProvider backed by an explicit hint list.
type StaticHintProvider struct {
	ID       string
	Class    ResourceClass
	HintList []Hint
}

func (p StaticHintProvider) ProviderID() string           { return p.ID }
func (p StaticHintProvider) ResourceClass() ResourceClass { return p.Class }
func (p StaticHintProvider) TopologyHints() []Hint        { return p.HintList }

// NewProviderHints converts a HintProvider to the serializable aggregation
// input used by the coordinator.
func NewProviderHints(provider HintProvider) ProviderHints {
	return ProviderHints{
		ProviderID:    provider.ProviderID(),
		ResourceClass: provider.ResourceClass(),
		Hints:         append([]Hint(nil), provider.TopologyHints()...),
	}
}

// ContainerHints groups provider hints belonging to one container.
type ContainerHints struct {
	ContainerID   string
	Role          ContainerRole
	ProviderHints []ProviderHints
}

// ContainerRole distinguishes InitContainer and regular containers.
type ContainerRole string

const (
	ContainerRoleRegular ContainerRole = "regular"
	ContainerRoleInit    ContainerRole = "init"
)

// FlattenContainerHints turns per-container hint groups into one pod-scoped
// provider list. Provider IDs are namespaced by container so two containers
// using the same resource manager remain independent Cartesian dimensions.
func FlattenContainerHints(containers []ContainerHints) []ProviderHints {
	flattened := make([]ProviderHints, 0)
	for _, container := range containers {
		for _, provider := range container.ProviderHints {
			providerID := provider.ProviderID
			if container.ContainerID != "" {
				providerID = container.ContainerID + "/" + providerID
			}
			hints := append([]Hint(nil), provider.Hints...)
			flattened = append(flattened, ProviderHints{
				ProviderID:    providerID,
				ResourceClass: provider.ResourceClass,
				Hints:         hints,
			})
		}
	}
	return flattened
}
