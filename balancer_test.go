package xdsbalancer

import (
	"context"
	"testing"
	"time"
)

func testBalancerConfig() HierarchicalConfig {
	return HierarchicalConfig{
		OverprovisioningFactor: 1.4,
		RingHash: RingHashConfig{
			MinRingSize: 16,
			MaxRingSize: 64,
			RingSize:    32,
		},
		Priorities: []PriorityConfig{
			{
				Name: "P0",
				WeightedTargets: []WeightedTargetConfig{
					{
						Name:   "T0",
						Weight: 1,
						Localities: []LocalityConfig{
							{
								Name:   "L0",
								Weight: 1,
								Endpoints: []Endpoint{
									{ID: "a", Address: "127.0.0.1:1"},
									{ID: "b", Address: "127.0.0.1:2"},
								},
							},
						},
					},
				},
			},
			{
				Name: "P1",
				WeightedTargets: []WeightedTargetConfig{
					{
						Name: "T1",
						Localities: []LocalityConfig{
							{
								Name:      "L1",
								Endpoints: []Endpoint{{ID: "c", Address: "127.0.0.1:3"}},
							},
						},
					},
				},
			},
		},
	}
}

func TestHierarchicalPlanAndPick(t *testing.T) {
	t.Parallel()
	balancer, err := NewHierarchicalBalancer(testBalancerConfig())
	if err != nil {
		t.Fatal(err)
	}
	plan := balancer.Plan()
	if !almostEqual(plan[0].HealthyFraction, 1) || plan[1].HealthyFraction != 0 {
		t.Fatalf("initial plan = %+v, want all P0", plan)
	}

	balancer.SetEndpointHealth("a", HealthTransientFailure)
	plan = balancer.Plan()
	if !almostEqual(plan[0].HealthyFraction, 0.7) || !almostEqual(plan[1].HealthyFraction, 0.3) {
		t.Fatalf("degraded plan = %+v, want P0=0.7 P1=0.3", plan)
	}

	seen := map[string]bool{}
	for i := 0; i < 500; i++ {
		result, err := balancer.Pick(string(rune(i)))
		if err != nil {
			t.Fatal(err)
		}
		seen[result.Endpoint.ID] = true
	}
	if !seen["b"] || !seen["c"] {
		t.Fatalf("unexpected endpoint coverage: %+v", seen)
	}
}

func TestHierarchicalRingSkipsEjected(t *testing.T) {
	t.Parallel()
	balancer, err := NewHierarchicalBalancer(testBalancerConfig())
	if err != nil {
		t.Fatal(err)
	}
	balancer.SetEndpointHealth("c", HealthTransientFailure)
	ring, ok := balancer.LocalityRing("P0", "T0", "L0")
	if !ok {
		t.Fatal("missing ring")
	}
	var key string
	for i := 0; i < 1000; i++ {
		candidate := string(rune(i))
		endpoint, err := ring.PickHealthy(candidate)
		if err != nil {
			t.Fatal(err)
		}
		if endpoint.ID == "a" {
			key = candidate
			break
		}
	}
	if key == "" {
		t.Fatal("could not find key for a")
	}
	result, err := balancer.Pick(key)
	if err != nil {
		t.Fatal(err)
	}
	if result.Endpoint.ID != "a" {
		t.Fatalf("key selected %q, want a", result.Endpoint.ID)
	}
	balancer.SetEndpointEjected("a", true)
	result, err = balancer.Pick(key)
	if err != nil {
		t.Fatal(err)
	}
	if result.Endpoint.ID != "b" {
		t.Fatalf("key selected %q after ejection, want b", result.Endpoint.ID)
	}
}

func TestHierarchicalDegradedFailover(t *testing.T) {
	t.Parallel()
	cfg := HierarchicalConfig{
		OverprovisioningFactor: 1.4,
		RingHash: RingHashConfig{
			MinRingSize: 16,
			MaxRingSize: 64,
			RingSize:    32,
		},
		Priorities: []PriorityConfig{
			{
				Name: "P0",
				WeightedTargets: []WeightedTargetConfig{
					{
						Name: "T0",
						Localities: []LocalityConfig{
							{
								Name: "L0",
								Endpoints: []Endpoint{
									{ID: "healthy", Health: HealthHealthy},
									{ID: "degraded-1", Health: HealthDegraded},
									{ID: "degraded-2", Health: HealthDegraded},
									{ID: "failed", Health: HealthTransientFailure},
								},
							},
						},
					},
				},
			},
		},
	}
	balancer, err := NewHierarchicalBalancer(cfg)
	if err != nil {
		t.Fatal(err)
	}
	plan := balancer.Plan()
	if !almostEqual(plan[0].HealthyFraction, 0.35) || !almostEqual(plan[0].DegradedFraction, 0.65) {
		t.Fatalf("plan = %+v, want healthy 0.35 degraded 0.65", plan[0])
	}

	seenHealthy := false
	seenDegraded := false
	for i := 0; i < 1000; i++ {
		result, err := balancer.Pick(string(rune(i)))
		if err != nil {
			t.Fatal(err)
		}
		if result.Endpoint.ID == "healthy" {
			seenHealthy = true
		} else {
			seenDegraded = true
			if result.Endpoint.ID == "failed" {
				t.Fatal("picked TRANSIENT_FAILURE endpoint")
			}
		}
	}
	if !seenHealthy || !seenDegraded {
		t.Fatalf("coverage healthy=%v degraded=%v", seenHealthy, seenDegraded)
	}
}

func TestHierarchicalOutlierAndBreakerIntegration(t *testing.T) {
	t.Parallel()
	cfg := testBalancerConfig()
	cfg.OutlierDetector = NewOutlierDetector(OutlierConfig{
		BaseEjectionTime:    time.Second,
		MaxEjectionPercent:  100,
		EnforcingPercentage: 100,
		FailurePercentage: &FailurePercentageConfig{
			Threshold:           10,
			RequestVolume:       1,
			MinimumHosts:        1,
			EnforcingPercentage: 100,
		},
	})
	cfg.CircuitBreaker = NewCircuitBreaker(CircuitBreakerConfig{MaxRequests: 1, MaxPendingRequests: 1})
	balancer, err := NewHierarchicalBalancer(cfg)
	if err != nil {
		t.Fatal(err)
	}

	now := time.Unix(1_700_000_000, 0)
	balancer.OutlierDetector().SetStats("a", 10, 10)
	balancer.OutlierDetector().SetStats("b", 10, 0)
	balancer.OutlierDetector().SetStats("c", 10, 0)
	events := balancer.EvaluateOutliers(now)
	if len(events) != 1 || events[0].HostID != "a" {
		t.Fatalf("ejections = %+v, want a", events)
	}
	for i := 0; i < 100; i++ {
		result, err := balancer.PickAt(string(rune(i)), now)
		if err != nil {
			t.Fatal(err)
		}
		if result.Endpoint.ID == "a" {
			t.Fatal("picked outlier-ejected endpoint")
		}
	}

	result, release, err := balancer.Acquire(context.Background(), "key")
	if err != nil {
		t.Fatal(err)
	}
	if result.Endpoint.ID == "" {
		t.Fatal("missing endpoint")
	}
	release()
}

func TestHierarchicalWeightedTargetsAndLocalities(t *testing.T) {
	t.Parallel()
	cfg := HierarchicalConfig{
		OverprovisioningFactor: 1.4,
		RingHash: RingHashConfig{
			MinRingSize: 16,
			MaxRingSize: 64,
			RingSize:    32,
		},
		Priorities: []PriorityConfig{
			{
				Name: "P0",
				WeightedTargets: []WeightedTargetConfig{
					{
						Name:   "heavy",
						Weight: 9,
						Localities: []LocalityConfig{
							{
								Name:      "heavy-local",
								Endpoints: []Endpoint{{ID: "heavy"}},
							},
						},
					},
					{
						Name:   "light",
						Weight: 1,
						Localities: []LocalityConfig{
							{
								Name:      "light-local",
								Endpoints: []Endpoint{{ID: "light"}},
							},
						},
					},
				},
			},
		},
	}
	balancer, err := NewHierarchicalBalancer(cfg)
	if err != nil {
		t.Fatal(err)
	}
	counts := map[string]int{}
	const picks = 5000
	for i := 0; i < picks; i++ {
		result, err := balancer.Pick("key-" + string(rune(i)))
		if err != nil {
			t.Fatal(err)
		}
		counts[result.Endpoint.ID]++
	}
	heavyRatio := float64(counts["heavy"]) / picks
	if heavyRatio < 0.85 || heavyRatio > 0.95 {
		t.Fatalf("heavy target ratio = %.3f (counts %+v), want around 0.9", heavyRatio, counts)
	}
}
