package xdsbalancer

import (
	"math"
	"testing"
)

func almostEqual(a, b float64) bool {
	return math.Abs(a-b) < 1e-9
}

func TestPriorityOverprovisioningExactOverflow(t *testing.T) {
	t.Parallel()
	allocations := ComputePriorityAllocation([]PriorityHealth{
		{Name: "P0", Healthy: 2, Total: 4},
		{Name: "P1", Healthy: 2, Total: 4},
	}, 1.4)

	if !almostEqual(allocations[0].HealthyFraction, 0.7) {
		t.Fatalf("P0 healthy = %v, want 0.7", allocations[0].HealthyFraction)
	}
	if !almostEqual(allocations[1].HealthyFraction, 0.3) {
		t.Fatalf("P1 healthy = %v, want 0.3", allocations[1].HealthyFraction)
	}
	if allocations[0].DegradedFraction != 0 || allocations[1].DegradedFraction != 0 {
		t.Fatalf("unexpected degraded traffic: %+v", allocations)
	}
}

func TestPriorityOverprovisioningSuppressesFailover(t *testing.T) {
	t.Parallel()
	allocations := ComputePriorityAllocation([]PriorityHealth{
		{Name: "P0", Healthy: 95, Total: 100},
		{Name: "P1", Healthy: 100, Total: 100},
	}, DefaultOverprovisioningFactor)

	if allocations[0].HealthyFraction != 1 {
		t.Fatalf("P0 healthy = %v, want 1", allocations[0].HealthyFraction)
	}
	if allocations[1].HealthyFraction != 0 {
		t.Fatalf("P1 healthy = %v, want 0", allocations[1].HealthyFraction)
	}
}

func TestPriorityDegradedUsesExactRemainingDeficit(t *testing.T) {
	t.Parallel()
	allocations := ComputePriorityAllocation([]PriorityHealth{
		{Name: "P0", Healthy: 2, Degraded: 1, Total: 4},
		{Name: "P1", Healthy: 0, Total: 4},
	}, 1.4)

	if !almostEqual(allocations[0].HealthyFraction, 0.7) {
		t.Fatalf("P0 healthy = %v, want 0.7", allocations[0].HealthyFraction)
	}
	if !almostEqual(allocations[0].DegradedFraction, 0.3) {
		t.Fatalf("P0 degraded = %v, want 0.3", allocations[0].DegradedFraction)
	}
	if !almostEqual(allocations[0].TotalFraction, 1) {
		t.Fatalf("P0 total = %v, want 1", allocations[0].TotalFraction)
	}
}

func TestPriorityAllocationUsesDefaultFactor(t *testing.T) {
	t.Parallel()
	allocations := ComputePriorityAllocation([]PriorityHealth{
		{Healthy: 1, Total: 2},
	}, 0)
	if !almostEqual(allocations[0].HealthyFraction, 0.7) {
		t.Fatalf("healthy fraction = %v, want 0.7", allocations[0].HealthyFraction)
	}
}
