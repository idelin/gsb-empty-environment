package hpa

import (
	"testing"
	"time"
)

func TestMultiplePodsAndPercentPolicies(t *testing.T) {
	now := time.Unix(50_000, 0)
	limiter := NewRateLimiter()

	rules := ScalingRules{
		Policies: []ScalingPolicy{
			{Type: PercentPolicy, Value: 10, PeriodSeconds: 60},
			{Type: PodsPolicy, Value: 4, PeriodSeconds: 60},
		},
		SelectPolicy: MaxPolicy,
	}
	result, err := limiter.Limit(now, 40, DirectionUp, rules)
	if err != nil {
		t.Fatalf("Limit: %v", err)
	}
	if result.AllowedLimit != 44 {
		t.Fatalf("allowed limit = %d, want 44", result.AllowedLimit)
	}

	rules.SelectPolicy = MinPolicy
	result, err = limiter.Limit(now, 40, DirectionUp, rules)
	if err != nil {
		t.Fatalf("Limit Min: %v", err)
	}
	if result.AllowedLimit != 44 {
		t.Fatalf("Min allowed limit = %d, want 44", result.AllowedLimit)
	}

	// At 72 replicas the rounded 10% allowance is 8 while the Pods allowance
	// remains 4.
	result, err = limiter.Limit(now, 72, DirectionUp, ScalingRules{
		Policies:     rules.Policies,
		SelectPolicy: MaxPolicy,
	})
	if err != nil {
		t.Fatalf("Limit at 72: %v", err)
	}
	if result.AllowedLimit != 80 {
		t.Fatalf("Max allowed limit = %d, want 80", result.AllowedLimit)
	}

	result, err = limiter.Limit(now, 72, DirectionUp, ScalingRules{
		Policies:     rules.Policies,
		SelectPolicy: MinPolicy,
	})
	if err != nil {
		t.Fatalf("Limit Min at 72: %v", err)
	}
	if result.AllowedLimit != 76 {
		t.Fatalf("Min allowed limit = %d, want 76", result.AllowedLimit)
	}
}

func TestSelectPolicyForScaleDown(t *testing.T) {
	now := time.Unix(60_000, 0)
	limiter := NewRateLimiter()
	rules := ScalingRules{
		Policies: []ScalingPolicy{
			{Type: PercentPolicy, Value: 20, PeriodSeconds: 60},
			{Type: PodsPolicy, Value: 2, PeriodSeconds: 60},
		},
		SelectPolicy: MaxPolicy,
	}

	result, err := limiter.Limit(now, 40, DirectionDown, rules)
	if err != nil {
		t.Fatalf("Limit down Max: %v", err)
	}
	if result.AllowedLimit != 32 {
		t.Fatalf("down Max allowed limit = %d, want 32", result.AllowedLimit)
	}

	rules.SelectPolicy = MinPolicy
	result, err = limiter.Limit(now, 40, DirectionDown, rules)
	if err != nil {
		t.Fatalf("Limit down Min: %v", err)
	}
	if result.AllowedLimit != 38 {
		t.Fatalf("down Min allowed limit = %d, want 38", result.AllowedLimit)
	}

	rules.SelectPolicy = DisabledPolicy
	result, err = limiter.Limit(now, 40, DirectionDown, rules)
	if err != nil {
		t.Fatalf("Limit down Disabled: %v", err)
	}
	if result.AllowedLimit != 40 || !result.Disabled {
		t.Fatalf("down Disabled = %+v, want 40 and disabled", result)
	}
}

func TestHistoricalChangesConsumePolicyBudget(t *testing.T) {
	now := time.Unix(70_000, 0)
	limiter := NewRateLimiter()
	limiter.RecordChange(now.Add(-10*time.Second), 40, 45)
	limiter.RecordChange(now.Add(-5*time.Second), 45, 48)

	rules := ScalingRules{
		Policies:     []ScalingPolicy{{Type: PercentPolicy, Value: 10, PeriodSeconds: 60}},
		SelectPolicy: MaxPolicy,
	}
	result, err := limiter.Limit(now, 48, DirectionUp, rules)
	if err != nil {
		t.Fatalf("Limit: %v", err)
	}
	if len(result.Policies) != 1 {
		t.Fatalf("policy detail count = %d, want 1", len(result.Policies))
	}
	detail := result.Policies[0]
	if detail.BaseReplicas != 40 {
		t.Fatalf("base = %d, want 40", detail.BaseReplicas)
	}
	if detail.Allowance != 4 {
		t.Fatalf("allowance = %d, want ceil(40*10%%)=4", detail.Allowance)
	}
	if detail.Consumed != 8 {
		t.Fatalf("consumed = %d, want 8", detail.Consumed)
	}
	if detail.Remaining != 0 {
		t.Fatalf("remaining = %d, want 0", detail.Remaining)
	}
	if result.AllowedLimit != 48 {
		t.Fatalf("allowed limit = %d, want no further growth above 48", result.AllowedLimit)
	}
}

func TestPercentUsesWindowStartBaseline(t *testing.T) {
	now := time.Unix(80_000, 0)
	limiter := NewRateLimiter()
	limiter.RecordChange(now.Add(-10*time.Second), 20, 22)

	result, err := limiter.Limit(now, 22, DirectionUp, ScalingRules{
		Policies:     []ScalingPolicy{{Type: PercentPolicy, Value: 10, PeriodSeconds: 60}},
		SelectPolicy: MaxPolicy,
	})
	if err != nil {
		t.Fatalf("Limit: %v", err)
	}
	if result.Policies[0].BaseReplicas != 20 {
		t.Fatalf("base = %d, want 20", result.Policies[0].BaseReplicas)
	}
	if result.Policies[0].Allowance != 2 {
		t.Fatalf("allowance = %d, want ceil(20*10%%)=2", result.Policies[0].Allowance)
	}
	if result.AllowedLimit != 22 {
		t.Fatalf("allowed limit = %d, want 22; must not use current 22 as percent baseline", result.AllowedLimit)
	}
}

func TestExpiredEventsDoNotConsumeBudget(t *testing.T) {
	now := time.Unix(90_000, 0)
	limiter := NewRateLimiter()
	limiter.RecordChange(now.Add(-61*time.Second), 20, 22)

	result, err := limiter.Limit(now, 22, DirectionUp, ScalingRules{
		Policies:     []ScalingPolicy{{Type: PercentPolicy, Value: 10, PeriodSeconds: 60}},
		SelectPolicy: MaxPolicy,
	})
	if err != nil {
		t.Fatalf("Limit: %v", err)
	}
	if result.Policies[0].BaseReplicas != 22 {
		t.Fatalf("base = %d, want 22 after expired event", result.Policies[0].BaseReplicas)
	}
	if result.AllowedLimit != 25 {
		t.Fatalf("allowed limit = %d, want 25", result.AllowedLimit)
	}
	if events := limiter.Events(); len(events) != 1 {
		t.Fatalf("retained events = %d, want 1 before explicit pruning", len(events))
	}
	limiter.Prune(now, 60*time.Second)
	if events := limiter.Events(); len(events) != 0 {
		t.Fatalf("retained events after pruning = %d, want 0", len(events))
	}
}
