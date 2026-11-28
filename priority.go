package xdsbalancer

import "math"

const floatEpsilon = 1e-12

// PriorityHealth is the health snapshot used by priority failover. Total
// includes healthy, degraded, and unhealthy endpoints. If Total is zero, it is
// inferred as Healthy+Degraded, which is convenient for tests and callers that
// only have serving endpoint counts.
type PriorityHealth struct {
	Name     string
	Healthy  int
	Degraded int
	Total    int
}

// PriorityStatus is an alias kept for callers that use "status" terminology.
type PriorityStatus = PriorityHealth

// NewPriorityHealth constructs a priority health snapshot.
func NewPriorityHealth(name string, healthy, degraded, total int) PriorityHealth {
	return PriorityHealth{Name: name, Healthy: healthy, Degraded: degraded, Total: total}
}

func (p PriorityHealth) total() int {
	if p.Total > 0 {
		return p.Total
	}
	total := p.Healthy + p.Degraded
	if total < 0 {
		return 0
	}
	return total
}

func (p PriorityHealth) healthyFraction() float64 {
	total := p.total()
	if total <= 0 || p.Healthy <= 0 {
		return 0
	}
	if p.Healthy >= total {
		return 1
	}
	return float64(p.Healthy) / float64(total)
}

// PriorityAllocation is the normalized traffic assigned to one priority.
// HealthyFraction and DegradedFraction are fractions of all cluster traffic,
// not fractions within the priority.
type PriorityAllocation struct {
	Index            int
	Name             string
	HealthyFraction  float64
	DegradedFraction float64
	TotalFraction    float64

	// HealthyCapacity is min(1, healthyRatio*overprovisioningFactor).
	HealthyCapacity float64
}

// PriorityTraffic is an alias for PriorityAllocation.
type PriorityTraffic = PriorityAllocation

// ComputePriorityAllocation distributes 100% of traffic over priorities using
// the xDS overprovisioning rule.
//
// A priority's healthy capacity is min(1, healthyRatio*factor). Capacity is
// consumed from P0 downward; only the exact remaining deficit is sent to the
// next priority. If all healthy capacity is exhausted, the remaining traffic is
// sent to degraded endpoints, preferring the highest priority that contains at
// least one degraded endpoint. This is deliberately not a binary all-or-nothing
// failover.
func ComputePriorityAllocation(priorities []PriorityHealth, factor float64) []PriorityAllocation {
	if factor <= 0 || math.IsNaN(factor) || math.IsInf(factor, 0) {
		factor = DefaultOverprovisioningFactor
	}

	allocations := make([]PriorityAllocation, len(priorities))
	remaining := 1.0

	for i, priority := range priorities {
		capacity := priority.healthyFraction() * factor
		if capacity > 1 {
			capacity = 1
		}
		if capacity < 0 {
			capacity = 0
		}

		take := math.Min(remaining, capacity)
		if take < floatEpsilon {
			take = 0
		}
		allocations[i] = PriorityAllocation{
			Index:           i,
			Name:            priority.Name,
			HealthyFraction: take,
			HealthyCapacity: capacity,
		}
		remaining -= take
		if remaining < floatEpsilon {
			remaining = 0
			break
		}
	}

	// Degraded endpoints are the final failover tier. A priority with any
	// degraded endpoints can serve the full remaining deficit; traffic still
	// drains from P0 downward.
	for i, priority := range priorities {
		if remaining <= floatEpsilon {
			break
		}
		if priority.Degraded <= 0 {
			continue
		}
		allocations[i].DegradedFraction = remaining
		remaining = 0
	}

	assigned := 0.0
	for i := range allocations {
		allocations[i].TotalFraction = allocations[i].HealthyFraction + allocations[i].DegradedFraction
		assigned += allocations[i].TotalFraction
	}

	// Remove tiny floating-point residue without perturbing every share.
	if assigned > 0 && math.Abs(assigned-1) < 1e-9 {
		delta := 1 - assigned
		for i := len(allocations) - 1; i >= 0; i-- {
			allocation := &allocations[i]
			if allocation.DegradedFraction > 0 {
				allocation.DegradedFraction += delta
				allocation.TotalFraction += delta
				break
			}
			if allocation.HealthyFraction > 0 {
				allocation.HealthyFraction += delta
				allocation.TotalFraction += delta
				break
			}
		}
	}

	return allocations
}

// AllocatePriorityTraffic is an alias for ComputePriorityAllocation.
func AllocatePriorityTraffic(priorities []PriorityHealth, factor float64) []PriorityAllocation {
	return ComputePriorityAllocation(priorities, factor)
}

// ComputePriorityAllocations is an alias for ComputePriorityAllocation.
func ComputePriorityAllocations(priorities []PriorityHealth, factor float64) []PriorityAllocation {
	return ComputePriorityAllocation(priorities, factor)
}

// PriorityFailover is an alias for ComputePriorityAllocation.
func PriorityFailover(priorities []PriorityHealth, factor float64) []PriorityAllocation {
	return ComputePriorityAllocation(priorities, factor)
}
