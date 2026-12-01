package chaos_test

import (
	"context"
	"errors"
	"testing"
	"time"

	"prescreen.local/ps-4186be676a/chaos"
)

func TestGuardrailBlastRadiusHardCap(t *testing.T) {
	catalog := sampleCatalog()
	hook := NewScriptedHook()
	engine := newTestEngine(t, catalog, hook, chaos.WithGuardrails(chaos.GuardrailConfig{
		MaxBlastRadiusPercent: 25,
		MaxAZsPerService:      3,
	}))
	ctx := context.Background()

	// 3/10 instances = 30% > 25%: hard reject before any injection.
	rejected := testPlan("blast-too-big", idsSelector("t1", "t2", "t3"), 40*time.Millisecond)
	result, err := engine.Run(ctx, rejected)
	if !errors.Is(err, chaos.ErrGuardrail) {
		t.Fatalf("want errors.Is(err, ErrGuardrail), got %v", err)
	}
	var guardErr *chaos.GuardrailError
	if !errors.As(err, &guardErr) {
		t.Fatalf("want *GuardrailError, got %T", err)
	}
	if !hasViolationCode(guardErr, chaos.CodeBlastRadius) {
		t.Fatalf("missing %s violation: %+v", chaos.CodeBlastRadius, guardErr.Violations)
	}
	if result == nil || result.Status != chaos.StatusRejected {
		t.Fatalf("result status = %v, want %s", result, chaos.StatusRejected)
	}
	if len(hook.InjectOrder()) != 0 {
		t.Fatalf("injection hook must not run after guardrail rejection, got %v", hook.InjectOrder())
	}
	if engine.Coordinator().ActiveCount() != 0 {
		t.Fatal("coordinator lease leaked after rejected run")
	}
	if err := result.Ledger.Verify(); err != nil {
		t.Fatalf("rejected ledger verify: %v", err)
	}
	if !ledgerHasType(result.Ledger, chaos.EvtGuardrailRejected) {
		t.Fatal("ledger missing guardrail_rejected event")
	}

	// Boundary: exactly 2/10 = 20% against a 20% cap is allowed (<=).
	boundaryHook := NewScriptedHook()
	boundaryEngine := newTestEngine(t, catalog, boundaryHook, chaos.WithGuardrails(chaos.GuardrailConfig{
		MaxBlastRadiusPercent: 20,
		MaxAZsPerService:      3,
	}))
	boundary := testPlan("blast-boundary", idsSelector("t1", "t2"), 30*time.Millisecond)
	boundaryResult, err := boundaryEngine.Run(ctx, boundary)
	if err != nil {
		t.Fatalf("boundary blast-radius plan rejected unexpectedly: %v", err)
	}
	if boundaryResult.Status != chaos.StatusCompleted {
		t.Fatalf("boundary status = %s reason = %s", boundaryResult.Status, boundaryResult.AbortReason)
	}
	if calls := boundaryHook.RollbackOrder(); len(calls) != 2 {
		t.Fatalf("want 2 rollback calls, got %d", len(calls))
	}
	if err := boundaryResult.Ledger.Verify(); err != nil {
		t.Fatalf("boundary ledger verify: %v", err)
	}
}

func TestGuardrailProtectedCoreLabelsNeverSelected(t *testing.T) {
	catalog := sampleCatalog()
	cfg := chaos.GuardrailConfig{
		MaxBlastRadiusPercent: 100,
		MaxAZsPerService:      5,
		ProtectedLabels: map[string][]string{
			"tier": {"core"}, // value blocklist
			"role": nil,      // key presence is protected
		},
	}
	hook := NewScriptedHook()
	engine := newTestEngine(t, catalog, hook, chaos.WithGuardrails(cfg))
	ctx := context.Background()

	cases := []struct {
		name     string
		selector chaos.Selector
		target   string
	}{
		{name: "blocked-value", selector: idsSelector("t4"), target: "t4"},
		{name: "protected-key-presence", selector: idsSelector("t7"), target: "t7"},
		{name: "mixed-selection", selector: idsSelector("t1", "t4"), target: "t4"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			result, err := engine.Run(ctx, testPlan("protected-"+tc.name, tc.selector, 20*time.Millisecond))
			if !errors.Is(err, chaos.ErrGuardrail) {
				t.Fatalf("want ErrGuardrail, got %v", err)
			}
			var guardErr *chaos.GuardrailError
			if !errors.As(err, &guardErr) {
				t.Fatalf("want *GuardrailError, got %T", err)
			}
			found := false
			for _, violation := range guardErr.Violations {
				if violation.Code == chaos.CodeProtectedLabel && violation.Fields["target"] == tc.target {
					found = true
				}
			}
			if !found {
				t.Fatalf("expected protected_label violation targeting %s, got %+v", tc.target, guardErr.Violations)
			}
			if result == nil || result.Status != chaos.StatusRejected {
				t.Fatalf("status = %v", result)
			}
			if len(hook.InjectOrder()) != 0 {
				t.Fatalf("protected core target must never be injected: %v", hook.InjectOrder())
			}
			if err := result.Ledger.Verify(); err != nil {
				t.Fatalf("ledger verify: %v", err)
			}
		})
	}

	// A target without protected labels runs normally.
	okResult, err := engine.Run(ctx, testPlan("protected-ok", idsSelector("t1"), 20*time.Millisecond))
	if err != nil {
		t.Fatalf("unexpected error for unprotected target: %v", err)
	}
	if okResult.Status != chaos.StatusCompleted {
		t.Fatalf("unprotected target status = %s", okResult.Status)
	}
	if len(hook.InjectOrder()) != 1 {
		t.Fatalf("want exactly 1 injection after allowed run, got %v", hook.InjectOrder())
	}
}

func TestGuardrailAZSpreadPerService(t *testing.T) {
	catalog := sampleCatalog()
	engine := newTestEngine(t, catalog, NewScriptedHook(), chaos.WithGuardrails(chaos.GuardrailConfig{
		MaxBlastRadiusPercent: 100,
		MaxAZsPerService:      1,
	}))
	ctx := context.Background()

	// Service api has targets in az-a (t1,t2) and az-b (t3,t4): two AZs.
	spreadResult, err := engine.Run(ctx, testPlan("az-spread", chaos.Selector{Service: "api"}, 20*time.Millisecond))
	if !errors.Is(err, chaos.ErrGuardrail) {
		t.Fatalf("want ErrGuardrail, got %v", err)
	}
	var guardErr *chaos.GuardrailError
	if !errors.As(err, &guardErr) {
		t.Fatalf("want *GuardrailError, got %T", err)
	}
	var azViolation *chaos.GuardrailViolation
	for index := range guardErr.Violations {
		if guardErr.Violations[index].Code == chaos.CodeAZSpread {
			azViolation = &guardErr.Violations[index]
		}
	}
	if azViolation == nil {
		t.Fatalf("missing az_spread_exceeded violation: %+v", guardErr.Violations)
	}
	if azViolation.Fields["service"] != "api" || azViolation.Fields["az_count"] != "2" {
		t.Fatalf("unexpected AZ violation fields: %+v", azViolation.Fields)
	}
	if spreadResult.Status != chaos.StatusRejected {
		t.Fatalf("status = %s", spreadResult.Status)
	}

	// Same service, single AZ is within the fence.
	okResult, err := engine.Run(ctx, testPlan("az-single", idsSelector("t1", "t2"), 20*time.Millisecond))
	if err != nil {
		t.Fatalf("single-AZ plan rejected: %v", err)
	}
	if okResult.Status != chaos.StatusCompleted {
		t.Fatalf("single-AZ status = %s", okResult.Status)
	}
}

func TestRun_SelectorResolutionFailures(t *testing.T) {
	engine := newTestEngine(t, sampleCatalog(), NewScriptedHook())
	ctx := context.Background()

	// Unknown explicit id is a resolution failure wrapping ErrUnknownTarget.
	missingResult, err := engine.Run(ctx, testPlan("missing-id", idsSelector("nope"), 10*time.Millisecond))
	if !errors.Is(err, chaos.ErrUnknownTarget) {
		t.Fatalf("want ErrUnknownTarget, got %v", err)
	}
	if missingResult == nil || missingResult.Status != chaos.StatusFailed {
		t.Fatalf("missing-id result status = %v", missingResult)
	}
	if err := missingResult.Ledger.Verify(); err != nil {
		t.Fatalf("ledger verify: %v", err)
	}

	// Label selector matching nothing is a rejected empty selection.
	emptyResult, err := engine.Run(ctx, testPlan("empty-selection",
		chaos.Selector{Labels: map[string]string{"does-not-exist": "true"}}, 10*time.Millisecond))
	if !errors.Is(err, chaos.ErrNoTargets) {
		t.Fatalf("want ErrNoTargets, got %v", err)
	}
	if emptyResult == nil || emptyResult.Status != chaos.StatusRejected {
		t.Fatalf("empty-selection result status = %v", emptyResult)
	}
}

func TestValidatePlanRejectsMalformedPlans(t *testing.T) {
	engine := newTestEngine(t, sampleCatalog(), NewScriptedHook())
	ctx := context.Background()

	malformed := []chaos.Plan{
		{ID: "", Actions: []chaos.Action{{Type: chaos.ActionLatency}}, Duration: time.Second},
		{ID: "no-actions", Duration: time.Second},
		{ID: "bad-action", Actions: []chaos.Action{{Type: "chaos.explode"}}, Duration: time.Second},
		{ID: "zero-duration", Actions: []chaos.Action{{Type: chaos.ActionLatency}}, Duration: 0},
		{ID: "nil-probe-check", Actions: []chaos.Action{{Type: chaos.ActionLatency}}, Duration: time.Second,
			Probes: []chaos.Probe{{Name: "broken"}}},
	}
	for index, plan := range malformed {
		result, err := engine.Run(ctx, plan)
		if !errors.Is(err, chaos.ErrInvalidPlan) {
			t.Errorf("case %d: want ErrInvalidPlan, got err=%v", index, err)
		}
		if result != nil {
			t.Errorf("case %d: want nil result for invalid plan, got %+v", index, result)
		}
	}
}

func TestNewEngineRejectsInvalidGuardrailConfig(t *testing.T) {
	hook := NewScriptedHook()
	if _, err := chaos.NewEngine(sampleCatalog(), hook, chaos.WithGuardrails(chaos.GuardrailConfig{
		MaxBlastRadiusPercent: 0,
	})); err == nil {
		t.Fatal("expected error for zero MaxBlastRadiusPercent")
	}
	if _, err := chaos.NewEngine(sampleCatalog(), hook, chaos.WithGuardrails(chaos.GuardrailConfig{
		MaxBlastRadiusPercent: 101,
	})); err == nil {
		t.Fatal("expected error for MaxBlastRadiusPercent > 100")
	}
	if _, err := chaos.NewEngine(nil, hook); err == nil {
		t.Fatal("expected error for nil catalog")
	}
}
