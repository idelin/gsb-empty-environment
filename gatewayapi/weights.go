package gatewayapi

import (
	"errors"
	"math/rand"
)

// ErrNoWeightedBackend is returned when every backend weight is zero or the
// rule has no backend references.
var ErrNoWeightedBackend = errors.New("no weighted backend with positive weight")

// ResolvedBackend is a compiled backend reference with authorization and
// effective weight information.
type ResolvedBackend struct {
	Ref                 BackendRef
	Target              NamespacedName
	Group               string
	Kind                string
	Weight              int
	RequestedWeight     *int
	Allowed             bool
	AuthorizationReason string
	Message             string
	GrantKey            NamespacedName
	PlaceholderStatus   int
}

// ChooseWeighted selects one positive-weight backend using cumulative weights.
// A nil random source uses the standard library global source. Weight-zero
// backends never receive traffic. Unauthorized placeholders remain in the
// weighted pool so their configured share can produce the required 500 result.
func ChooseWeighted(backends []ResolvedBackend, rng *rand.Rand) (ResolvedBackend, error) {
	totalWeight := 0
	for _, backend := range backends {
		if backend.Weight > 0 {
			totalWeight += backend.Weight
		}
	}
	if totalWeight <= 0 {
		return ResolvedBackend{}, ErrNoWeightedBackend
	}

	var roll int
	if rng != nil {
		roll = rng.Intn(totalWeight)
	} else {
		roll = rand.Intn(totalWeight)
	}

	for _, backend := range backends {
		if backend.Weight <= 0 {
			continue
		}
		roll -= backend.Weight
		if roll < 0 {
			return backend, nil
		}
	}

	return ResolvedBackend{}, ErrNoWeightedBackend
}

// WeightDistribution returns the cumulative weight and positive-weight count.
func WeightSummary(backends []ResolvedBackend) (total int, positive int) {
	for _, backend := range backends {
		if backend.Weight > 0 {
			total += backend.Weight
			positive++
		}
	}
	return total, positive
}
